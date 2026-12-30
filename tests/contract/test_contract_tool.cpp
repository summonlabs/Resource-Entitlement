// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// What the README promises about the command line tool.

#include "contract_common.hpp"

#include <fstream>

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
namespace fs = std::filesystem;

namespace {

std::string text_of(const fs::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

/// Runs the tool; fails when it ends otherwise or does not say \p words.
std::string run(int code, const std::vector<std::string>& arguments, const std::string& words = {}) {
  const re_test::ProcessResult result = re_test::run_process(fs::path(ENTL_TOOL_PATH), arguments);
  if (result.exit_code != code || result.output.find(words) == std::string::npos) {
    std::string line = "entl";
    for (const std::string& argument : arguments) {
      line += " " + argument.substr(0, 80);
    }
    RE_FAIL(line + ": exit " + std::to_string(result.exit_code) + ", expected " + std::to_string(code) + " and '" +
            words + "'\n" + result.output.substr(0, 600));
  }
  return result.output;
}

std::string field(const std::string& json, const std::string& key) {
  const std::string start = "\"" + key + "\":\"";
  const std::size_t at = json.find(start);
  if (at == std::string::npos) {
    throw re_test::AbortTest("no " + key + " in " + json.substr(0, 400));
  }
  const std::size_t from = at + start.size();
  return json.substr(from, json.find('"', from) - from);
}

struct Ledger {
  explicit Ledger(std::string_view label, const fs::path& leaf = "ledger")
      : root(label), directory(text_of(root.path() / leaf)) {
    (void)run(0, {"init", "--dir", directory});
    (void)run(0, {"authority", "--dir", directory, "--publisher", "capacity", "--capacity-generation", "1", "--now",
                  "2026-02-01T00:00:00Z"});
  }

  std::string document(const std::string& name, const std::string& extra = {},
                       const std::string& digest = std::string(64u, '3')) const {
    const fs::path path = root.path() / name;
    std::ofstream(path) << "tenant=tenant-a\nservice=inference\nservice-class=gold\nfacility=dc-1\n"
                           "resource-type=accelerator\nscope=pool-a\nunit=count\nquantity=100\n"
                           "effective-from=2026-01-01T00:00:00Z\nexpires-at=2100-01-01T00:00:00Z\n"
                           "admission-digest="
                        << digest << "\nactor=operator-1\n"
                        << extra;
    return text_of(path);
  }

  std::string grant() const { return field(run(0, {"grant", "--dir", directory, "--request", document("grant.txt")}), "id"); }

  re_test::TempDirectory root;
  std::string directory;
};

}  // namespace

RE_TEST(contract, a_retry_without_an_instant_is_a_replay) {
  const Ledger on("tool-retry");
  const std::vector<std::string> publish = {"authority", "--dir", on.directory, "--publisher", "capacity",
                                            "--capacity-generation", "3"};
  (void)run(0, publish, "\"replayed\":false");
  (void)run(0, publish, "\"replayed\":true");
  const std::string id = on.grant();
  const std::vector<std::string> draw = {"draw", "--dir", on.directory, "--id", id, "--revision", "1",
                                         "--quantity", "5", "--unit", "count", "--actor", "operator-1"};
  (void)run(0, draw, "\"replayed\":false");
  (void)run(0, draw, "\"replayed\":true");
  (void)run(0, {"show", "--dir", on.directory, "--id", id}, "\"remaining\":{\"unit\":\"count\",\"units\":95}");
}

RE_TEST(contract, the_same_document_is_the_same_grant) {
  const Ledger on("tool-document");
  const std::string document = on.document("grant.txt");
  const std::string first = run(0, {"grant", "--dir", on.directory, "--request", document}, "\"replayed\":false");
  const std::string again = run(0, {"grant", "--dir", on.directory, "--request", document}, "\"replayed\":true");
  RE_CHECK_EQ(field(again, "id"), field(first, "id"));
  (void)run(0, {"grant", "--dir", on.directory, "--request", document, "--now", "2026-06-01T00:00:00Z"},
            "\"replayed\":true");
  (void)run(0, {"stats", "--dir", on.directory}, "\"entitlement_count\":1");
}

RE_TEST(contract, names_in_any_script_are_kept) {
  const Ledger on("tool-names", fs::path(u8"\u043a\u043d\u0438\u0433\u0430-\u65e5\u672c"));
  RE_CHECK(fs::exists(on.root.path() / fs::path(u8"\u043a\u043d\u0438\u0433\u0430-\u65e5\u672c") / "manifest.a"));
  (void)run(0, {"init", "--dir", on.directory}, "\xd0\xba\xd0\xbd\xd0\xb8\xd0\xb3\xd0\xb0-\xe6\x97\xa5\xe6\x9c\xac");
  const std::string id = on.grant();
  const std::string note = "\xd0\xbf\xd0\xb0\xd1\x83\xd0\xb7\xd0\xb0";
  (void)run(0, {"suspend", "--dir", on.directory, "--id", id, "--revision", "1", "--actor", "operator-1", "--note", note});
  (void)run(0, {"show", "--dir", on.directory, "--id", id}, "\"note\":\"" + note + "\"");
}

RE_TEST(contract, a_benchmark_leaves_a_ledger_alone) {
  const Ledger on("tool-bench");
  const std::string id = on.grant();
  (void)run(3, {"bench", "--dir", on.directory, "--grants", "1", "--verifies", "1", "--draws", "0"},
            "store_already_exists");
  (void)run(0, {"verify", "--dir", on.directory, "--id", id}, "\"authorized\":true");
  (void)run(0, {"stats", "--dir", on.directory}, "\"entitlement_count\":1");
}

RE_TEST(contract, evidence_is_waived_only_on_request) {
  const Ledger on("tool-evidence");
  const std::string document = on.document("grant.txt", "", std::string(64u, '0'));
  (void)run(2, {"grant", "--dir", on.directory, "--request", document}, "invalid_digest");
  (void)run(0, {"grant", "--dir", on.directory, "--request", document, "--require-admission-evidence", "false"},
            "\"ok\":true");
}

RE_TEST(contract, an_option_without_effect_is_refused) {
  const Ledger on("tool-foreign");
  const std::string id = on.grant();
  (void)run(2, {"suspend", "--dir", on.directory, "--id", id, "--revision", "1", "--actor", "operator-1", "--cascade",
                "true"},
            "--cascade");
  (void)run(2, {"transfer", "--dir", on.directory, "--id", id, "--revision", "1", "--mode", "move", "--target",
                "tenant-b", "--actor", "operator-1", "--priority-class", "background"},
            "priority");
  (void)run(0, {"show", "--dir", on.directory, "--id", id}, "\"revision\":1");
}

RE_TEST(contract, a_key_without_a_value_is_refused) {
  const Ledger on("tool-empty-key");
  (void)run(2, {"grant", "--dir", on.directory, "--request", on.document("rank.txt", "priority-rank=\n")},
            "priority-rank");
  (void)run(2, {"grant", "--dir", on.directory, "--request", on.document("fence.txt", "fence=\n")}, "fence");
}

RE_TEST(contract, the_tool_verifies_every_token_it_issues) {
  const Ledger on("tool-token");
  const std::string id = on.grant();
  {
    // A record that changed hands often, with a note each time.
    const auto store = must(re_test::open_store_at(on.root.path() / "ledger"), "open");
    const EntitlementId record = re_test::entitlement_id(id);
    for (int index = 0; index < 110; ++index) {
      const entl::Entitlement current = record_of(*store, record);
      entl::TransferRequest move;
      move.request_id = re_test::request_id("move-" + std::to_string(index));
      move.now = current.updated_at;
      move.source = record;
      move.expected_revision = current.revision;
      move.target_holder = re_test::must_parse<entl::TenantId>(index % 2 == 0 ? "tenant-b" : "tenant-a");
      move.actor = actor();
      move.note = std::string(250u, 'n');
      (void)must(store->transfer(move), "move");
    }
  }
  const std::string token = field(run(0, {"token", "--dir", on.directory, "--id", id}), "token_hex");
  RE_CHECK(token.size() > 65536u);
  const fs::path file = on.root.path() / "token.txt";
  { std::ofstream(file) << token << "\n"; }
  (void)run(0, {"verify-token", "--dir", on.directory, "--token", "file:" + text_of(file)}, "\"authorized\":true");
}

RE_TEST(contract, the_counters_of_a_store_are_shown) {
  const Ledger on("tool-counters");
  (void)on.grant();
  const std::string output = run(0, {"stats", "--dir", on.directory}, "\"log_segment_count\":1");
  RE_CHECK(output.find("\"log_bytes\":0,") == std::string::npos);
}

#if defined(_WIN32)
RE_TEST(contract, an_answer_that_could_not_be_written_is_an_error) {
  re_test::TempDirectory root("tool-output");
  const fs::path sink = root.path() / "output.txt";
  { std::ofstream(sink) << "x"; }
  SECURITY_ATTRIBUTES inherit{};
  inherit.nLength = sizeof(inherit);
  inherit.bInheritHandle = TRUE;
  // Opened for reading only, so nothing can be written to it.
  const HANDLE out = CreateFileW(sink.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  RE_REQUIRE(out != INVALID_HANDLE_VALUE);
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = out;
  startup.hStdError = out;
  PROCESS_INFORMATION process{};
  std::wstring line = L"\"" + fs::path(ENTL_TOOL_PATH).wstring() + L"\" version";
  const BOOL started =
      CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  DWORD code = 0;
  if (started != FALSE) {
    WaitForSingleObject(process.hProcess, INFINITE);
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
  }
  CloseHandle(out);
  RE_REQUIRE(started != FALSE);
  RE_CHECK_EQ(static_cast<int>(code), 3);
}
#endif
