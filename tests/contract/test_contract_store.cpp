// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// What the README promises about the store directory: recovery chooses one
// authoritative generation, an interrupted step never closes the store, and a
// reader changes nothing.

#include "contract_common.hpp"

#include <atomic>
#include <fstream>
#include <functional>
#include <map>
#include <thread>

#include "durable.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace contract;
namespace detail = entl::detail;
namespace fs = std::filesystem;

namespace {

entl::StoreOpenOptions small_segments(const fs::path& directory) {
  entl::StoreOpenOptions options = re_test::test_options(directory);
  options.max_segment_bytes = 4096u;
  options.max_journal_entry_bytes = 4096u;
  return options;
}

std::uint64_t number_at(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 8u; ++i) {
    value |= static_cast<std::uint64_t>(bytes.at(offset + i)) << (8u * i);
  }
  return value;
}

/// The marks of the two fence slots; an empty slot is 0 as well.
std::pair<std::uint64_t, std::uint64_t> fence_marks(const fs::path& directory) {
  const std::vector<std::uint8_t> bytes = re_test::read_bytes(detail::fence_path(directory));
  return {number_at(bytes, 12u), number_at(bytes, detail::kFenceSlotSize + 12u)};
}

fs::path newest_manifest(const fs::path& directory) {
  const fs::path first = detail::manifest_path(directory, 0);
  const fs::path second = detail::manifest_path(directory, 1);
  return number_at(re_test::read_bytes(first), 12u) > number_at(re_test::read_bytes(second), 12u) ? first : second;
}

fs::path older_manifest(const fs::path& directory) {
  const fs::path first = detail::manifest_path(directory, 0);
  return newest_manifest(directory) == first ? detail::manifest_path(directory, 1) : first;
}

/// Three commits: a publication and two grants.
std::vector<EntitlementId> fill(entl::Store& store) {
  (void)must(store.update_authority(publication(store, "fill", 1u)), "publish");
  return {must(store.grant(grant_request("fill-1", 10u)), "grant").primary_id,
          must(store.grant(grant_request("fill-2", 10u)), "grant").primary_id};
}

std::vector<fs::path> journal_of(const fs::path& directory) {
  std::vector<fs::path> segments;
  for (const auto& entry : fs::directory_iterator(directory)) {
    std::uint32_t index = 0;
    if (detail::parse_segment_name(entry.path().filename().string(), index)) {
      segments.push_back(entry.path());
    }
  }
  std::sort(segments.begin(), segments.end());
  return segments;
}

}  // namespace

RE_TEST(contract, a_mistyped_path_is_left_alone) {
  re_test::TempDirectory directory("contract-mistyped");
  const fs::path missing = directory.path() / "missing";
  expect_refusal(re_test::open_store_at(missing), ErrorCode::kStoreNotFound, "a writer at a missing directory");
  RE_CHECK(!fs::exists(missing));
  expect_refusal(re_test::open_store_at(directory.path()), ErrorCode::kStoreNotFound, "a writer at an empty one");
  RE_CHECK(fs::is_empty(directory.path()));
  expect_refusal(entl::Store::inspect(missing), ErrorCode::kStoreNotFound, "a reader at a missing directory");
}

RE_TEST(contract, a_store_may_be_named_by_a_relative_path) {
  re_test::TempDirectory directory("contract-relative");
  const fs::path before = fs::current_path();
  fs::current_path(directory.path());
  const bool created = re_test::open_store_at("ledger", true).has_value();
  const bool found = re_test::open_store_at("ledger").has_value();
  fs::current_path(before);
  RE_CHECK(created);
  RE_CHECK(found);
  RE_CHECK(fs::exists(directory.path() / "ledger" / "manifest.a"));
}

RE_TEST(contract, an_inspection_creates_nothing) {
  re_test::TempDirectory directory("contract-inspect");
  { (void)fill(*must(re_test::open_store_at(directory.path(), true), "open")); }
  fs::remove(detail::lock_path(directory.path()));
  const entl::InspectionReport report = must(entl::Store::inspect(directory.path()), "inspect");
  RE_CHECK(report.writer_lock_free);
  RE_CHECK(!fs::exists(detail::lock_path(directory.path())));
}

RE_TEST(contract, the_newest_fence_mark_is_never_overwritten) {
  re_test::TempDirectory directory("contract-fence");
  { (void)fill(*must(re_test::open_store_at(directory.path(), true), "open")); }
  const auto before = fence_marks(directory.path());
  RE_CHECK_EQ(std::max(before.first, before.second), std::uint64_t{3});
  {
    const auto store = must(re_test::open_store_at(directory.path()), "reopen");
    (void)must(store->grant(grant_request("fourth", 10u)), "grant");
  }
  const auto after = fence_marks(directory.path());
  RE_CHECK_EQ(std::max(after.first, after.second), std::uint64_t{4});
  RE_CHECK_EQ(std::min(after.first, after.second), std::uint64_t{3});
}

RE_TEST(contract, a_lagging_fence_is_caught_up_beside_its_only_mark) {
  re_test::TempDirectory directory("contract-lagging");
  std::vector<std::uint8_t> created;
  {
    const auto store = must(re_test::open_store_at(directory.path(), true), "open");
    created = re_test::read_bytes(detail::fence_path(directory.path()));
    (void)must(store->update_authority(publication(*store, "first", 1u)), "publish");
  }
  // As a crash between the publication and the fence leaves it.
  re_test::write_bytes(detail::fence_path(directory.path()), created);
  { (void)must(re_test::open_store_at(directory.path()), "reopen"); }
  const std::vector<std::uint8_t> bytes = re_test::read_bytes(detail::fence_path(directory.path()));
  RE_REQUIRE(bytes.size() == created.size());
  RE_CHECK(std::equal(created.begin(), created.begin() + detail::kFenceSlotSize, bytes.begin()));
  RE_CHECK_EQ(fence_marks(directory.path()).second, std::uint64_t{1});
}

RE_TEST(contract, an_unpublished_record_does_not_end_a_segment) {
  re_test::TempDirectory directory("contract-unpublished");
  entl::StoreOpenOptions options = small_segments(directory.path());
  // The slot the next commit publishes into cannot be opened, once.
  fs::path slot;
  const fs::path aside = directory.path() / "aside";
  bool block = false;
  options.commit_stage_observer = [&](entl::CommitStage stage) {
    if (block && stage == entl::CommitStage::kAfterFlushBeforeManifest) {
      slot = older_manifest(directory.path());
      fs::rename(slot, aside);
      fs::create_directory(slot);
      block = false;
    }
  };
  std::uint64_t committed = 0;
  {
    const auto store = must(entl::Store::open(options), "open");
    const std::vector<EntitlementId> ids = fill(*store);
    (void)must(store->grant(grant_request("third", 1u)), "grant");
    auto draw = request_for<entl::DrawRequest>(*store, ids[0], "draw");
    draw.quantity = count(1u);
    block = true;
    RE_CHECK(!store->draw(draw).has_value());
    fs::remove(slot);
    fs::rename(aside, slot);
    RE_REQUIRE(journal_of(directory.path()).size() == 1u);
    (void)merge(*store, ids[0], ids[1], "merge");
    RE_REQUIRE(journal_of(directory.path()).size() == 2u);
    committed = store->commit_seq().value();
  }
  const auto store = must(re_test::open_store_at(directory.path()), "reopen");
  RE_CHECK_EQ(store->commit_seq().value(), committed);
}

RE_TEST(contract, a_covered_segment_that_stayed_behind_does_no_harm) {
  re_test::TempDirectory directory("contract-behind");
  const entl::StoreOpenOptions options = small_segments(directory.path());
  {
    const auto store = must(entl::Store::open(options), "open");
    publish_first(*store);
    for (std::uint64_t index = 0; journal_of(directory.path()).size() < 4u; ++index) {
      (void)must(store->grant(grant_request("grant-" + std::to_string(index), 1u)), "grant");
    }
    // One of the segments cannot be removed; here it comes back.
    const fs::path behind = detail::segment_path(directory.path(), 1u);
    const std::vector<std::uint8_t> bytes = re_test::read_bytes(behind);
    (void)must(store->compact(), "compact");
    RE_CHECK(!fs::exists(behind));
    re_test::write_bytes(behind, bytes);
  }
  const auto store = must(entl::Store::open(options), "reopen");
  (void)must(store->grant(grant_request("after", 1u)), "grant");
  (void)must(store->compact(), "compact again");
  RE_CHECK_EQ(journal_of(directory.path()).size(), std::size_t{1});
}

RE_TEST(contract, a_reader_beside_a_writer_sees_a_whole_store) {
  re_test::TempDirectory directory("contract-beside");
  const auto store = must(re_test::open_store_at(directory.path(), true), "open");
  const EntitlementId id = fill(*store).front();
  std::atomic<bool> done{false};
  std::string refusal;
  std::uint64_t opened = 0;
  std::thread reader([&] {
    entl::StoreOpenOptions options = re_test::test_options(directory.path(), false);
    options.read_only = true;
    while (!done.load() && refusal.empty()) {
      const auto seen = entl::Store::open(options);
      if (seen.has_value()) {
        ++opened;
      } else {
        refusal = seen.error().to_string();
      }
    }
  });
  std::string failed;
  for (std::uint64_t index = 0; index < 200u && failed.empty(); ++index) {
    auto suspend = request_for<entl::SuspendRequest>(*store, id, "suspend-" + std::to_string(index));
    const auto suspended = store->suspend(suspend);
    auto resume = request_for<entl::ResumeRequest>(*store, id, "resume-" + std::to_string(index));
    const auto resumed = store->resume(resume);
    if (!suspended.has_value() || !resumed.has_value()) {
      failed = "a commit was refused";
    } else if (index % 5u == 4u && !store->compact().has_value()) {
      failed = "a compaction was refused";
    }
  }
  done.store(true);
  reader.join();
  RE_CHECK_EQ(failed, std::string());
  RE_CHECK_EQ(refusal, std::string());
  RE_CHECK(opened > 0u);
}

#if defined(_WIN32)
RE_TEST(contract, a_manifest_in_use_is_not_a_damaged_one) {
  re_test::TempDirectory directory("contract-in-use");
  { (void)fill(*must(re_test::open_store_at(directory.path(), true), "open")); }
  const HANDLE scanner = CreateFileW(newest_manifest(directory.path()).c_str(), GENERIC_READ, 0, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  RE_REQUIRE(scanner != INVALID_HANDLE_VALUE);
  const auto opened = re_test::open_store_at(directory.path());
  CloseHandle(scanner);
  expect_refusal(opened, ErrorCode::kIoError, "an open while another program reads the newest manifest");
  (void)must(re_test::open_store_at(directory.path()), "open afterwards");
}
#endif

RE_TEST(contract, a_newer_format_is_not_damage) {
  re_test::TempDirectory directory("contract-format");
  { (void)fill(*must(re_test::open_store_at(directory.path(), true), "open")); }
  const fs::path path = newest_manifest(directory.path());
  std::vector<std::uint8_t> bytes = re_test::read_bytes(path);
  bytes.at(4) = 2u;
  const std::uint32_t checksum = entl::crc32c({bytes.data(), detail::kManifestCrcOffset});
  for (std::size_t i = 0; i < 4u; ++i) {
    bytes.at(detail::kManifestCrcOffset + i) = static_cast<std::uint8_t>((checksum >> (8u * i)) & 0xFFu);
  }
  const entl::Sha256Digest digest =
      entl::Sha256::hash(std::span<const std::uint8_t>(bytes.data(), detail::kManifestDigestOffset));
  std::copy(digest.bytes().begin(), digest.bytes().end(),
            bytes.begin() + static_cast<std::ptrdiff_t>(detail::kManifestDigestOffset));
  re_test::write_bytes(path, bytes);
  expect_refusal(re_test::open_store_at(directory.path()), ErrorCode::kUnsupportedFormat, "a store of format 2");
  RE_CHECK(re_test::read_bytes(path) == bytes);
}

RE_TEST(contract, a_file_name_in_any_script_does_no_harm) {
  re_test::TempDirectory directory("contract-names");
  { (void)fill(*must(re_test::open_store_at(directory.path(), true), "open")); }
  const fs::path note = directory.path() / fs::path(u8"\u0437\u0430\u043c\u0435\u0442\u043a\u0430-\u65e5\u672c.txt");
  { std::ofstream(note) << "not a part of the store"; }
  RE_REQUIRE(fs::exists(note));
  RE_CHECK(entl::Store::inspect(directory.path()).has_value());
  const auto store = must(re_test::open_store_at(directory.path()), "open");
  (void)must(store->compact(), "compact");
  RE_CHECK(fs::exists(note));
}

RE_TEST(contract, a_foreign_file_is_not_a_leftover) {
  re_test::TempDirectory directory("contract-foreign");
  { (void)fill(*must(re_test::open_store_at(directory.path(), true), "open")); }
  const fs::path foreign = directory.path() / "handover.tmp-1.txt";
  const fs::path leftover = directory.path() / "fence.bin.tmp-0-0";
  { std::ofstream(foreign) << "kept"; }
  { std::ofstream(leftover) << "left by a crash"; }
  { (void)must(re_test::open_store_at(directory.path()), "open"); }
  RE_CHECK(fs::exists(foreign));
  RE_CHECK(!fs::exists(leftover));
}

RE_TEST(contract, the_statistics_describe_the_journal) {
  re_test::TempDirectory directory("contract-statistics");
  const entl::StoreOpenOptions options = small_segments(directory.path());
  const auto matches = [&](const entl::Store& store, const char* what) {
    std::uint64_t bytes = 0;
    const std::vector<fs::path> segments = journal_of(directory.path());
    for (const fs::path& segment : segments) {
      bytes += fs::file_size(segment);
    }
    const entl::StoreStats stats = store.stats();
    if (stats.log_segment_count != segments.size() || stats.log_bytes != bytes) {
      RE_FAIL(std::string(what) + ": " + std::to_string(stats.log_segment_count) + " segments with " +
              std::to_string(stats.log_bytes) + " bytes, the directory holds " + std::to_string(segments.size()) +
              " with " + std::to_string(bytes));
    }
  };
  {
    const auto store = must(entl::Store::open(options), "open");
    publish_first(*store);
    for (std::uint64_t index = 0; journal_of(directory.path()).size() < 3u; ++index) {
      (void)must(store->grant(grant_request("grant-" + std::to_string(index), 1u)), "grant");
    }
    matches(*store, "the writer");
  }
  {
    entl::StoreOpenOptions reading = re_test::test_options(directory.path(), false);
    reading.read_only = true;
    matches(*must(entl::Store::open(reading), "read"), "a reader");
  }
  const auto store = must(entl::Store::open(options), "reopen");
  matches(*store, "the next writer");
  (void)must(store->compact(), "compact");
  matches(*store, "after a compaction");
}

RE_TEST(contract, a_split_and_a_delegation_are_recorded_as_such) {
  re_test::TempDirectory directory("contract-kinds");
  {
    const auto store = must(re_test::open_store_at(directory.path(), true), "open");
    publish_first(*store);
    const EntitlementId id = must(store->grant(grant_request("source", 100u)), "grant").primary_id;
    (void)hand_on(*store, id, "split", TransferMode::kSplit, 10u);
    (void)hand_on(*store, id, "delegate", TransferMode::kDelegate, 10u);
    (void)hand_on(*store, id, "move", TransferMode::kMove, 0u);
  }
  const std::vector<std::uint8_t> bytes = re_test::read_bytes(detail::segment_path(directory.path(), 0u));
  std::string kinds;
  for (std::size_t offset = 0; offset < bytes.size();) {
    const auto record = must(
        detail::decode_log_record(std::span<const std::uint8_t>(bytes.data() + offset, bytes.size() - offset)), "decode");
    kinds += std::string(detail::journal_kind_name(record.header.kind)) + " ";
    offset += record.total_length;
  }
  RE_CHECK_EQ(kinds, std::string("authority_update grant split delegate move "));
}

RE_TEST(contract, a_commit_holds_no_more_than_the_reader_accepts) {
  re_test::TempDirectory directory("contract-many");
  entl::StoreOpenOptions options = re_test::test_options(directory.path());
  options.max_segment_bytes = 64u * 1024u * 1024u;
  options.max_journal_entry_bytes = 64u * 1024u * 1024u;
  EntitlementId parent;
  {
    const auto store = must(entl::Store::open(options), "open");
    publish_first(*store);
    parent = must(store->grant(grant_request("parent", 10000u)), "grant").primary_id;
  }
  {
    // One delegate more than an outcome can name, written as a snapshot.
    auto opened = must(detail::DurableStore::open(options), "open the directory");
    const entl::Entitlement source = *opened.state.find(parent);
    for (std::uint64_t index = 0; index < 4096u; ++index) {
      entl::Entitlement child = source;
      child.id = EntitlementId::derive("child-" + std::to_string(index));
      child.relation = entl::LineageRelation::kDelegatedFrom;
      child.sources = {parent};
      child.granted = count(1u);
      child.remaining = count(1u);
      opened.state.insert_or_replace(child);
    }
    (void)must(opened.store->write_snapshot(opened.state), "snapshot");
  }
  {
    const auto store = must(entl::Store::open(options), "reopen");
    expect_refusal(store->revoke(request_for<entl::RevokeRequest>(*store, parent, "cascade")),
                   ErrorCode::kLimitExceeded, "a revocation of 4097 records");
    revoke(*store, parent, "alone", false);
  }
  const auto store = must(entl::Store::open(options), "open after the refusal");
  RE_CHECK_EQ(store->stats().terminal_count, std::size_t{1});
}
