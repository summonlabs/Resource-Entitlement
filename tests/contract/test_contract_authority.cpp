// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// What the README promises about authority: it is never duplicated, stale
// authority stays fenced, and every refusal names its faults in a fixed order.

#include "contract_common.hpp"

#include <optional>

using namespace contract;
using entl::EntitlementState;
using re_test::StoreFixture;

namespace {

entl::ExpectedContext context_of(const entl::Entitlement& record) {
  entl::ExpectedContext context;
  context.holder = record.holder;
  context.service = record.service;
  context.service_class = record.service_class;
  context.scope = record.scope;
  context.unit = record.unit;
  return context;
}

entl::VerificationDecision decide_token(const entl::Store& store, const entl::EntitlementToken& token) {
  const std::vector<std::uint8_t> bytes = token.encode();
  entl::VerifyTokenRequest request;
  request.now = re_test::instant(1700001000);
  request.token = bytes;
  return must(store.verify_token(request), "verify_token");
}

void expect_state(const entl::Store& store, const EntitlementId& id, EntitlementState wanted, const char* what) {
  const EntitlementState seen = record_of(store, id).state;
  if (seen != wanted) {
    RE_FAIL(std::string(what) + " is " + entl::entitlement_state_name(seen) + ", expected " +
            entl::entitlement_state_name(wanted));
  }
}

}  // namespace

RE_TEST(contract, a_release_does_not_bring_back_delegated_authority) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  const EntitlementId source = must(store.grant(grant_request("source", 100u)), "grant").primary_id;
  (void)hand_on(store, source, "delegate", TransferMode::kDelegate, 40u);
  auto draw = request_for<entl::DrawRequest>(store, source, "draw");
  draw.quantity = count(10u);
  (void)must(store.draw(draw), "draw");
  auto release = request_for<entl::ReleaseRequest>(store, source, "release-too-much");
  release.quantity = count(11u);
  expect_refusal(store.release(release), ErrorCode::kLimitExceeded, "release of 11 after a draw of 10");
  RE_CHECK_EQ(record_of(store, source).remaining.units(), std::uint64_t{50});
  release = request_for<entl::ReleaseRequest>(store, source, "release");
  release.quantity = count(10u);
  (void)must(store.release(release), "release of what was drawn");
  RE_CHECK_EQ(record_of(store, source).remaining.units(), std::uint64_t{60});
}

RE_TEST(contract, a_context_mismatch_outranks_the_lifecycle) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  const EntitlementId id = must(store.grant(grant_request("mismatch", 10u)), "grant").primary_id;
  revoke(store, id, "revoke");
  entl::VerifyRequest request;
  request.id = id;
  request.now = re_test::instant(1700001000);
  request.expected = context_of(record_of(store, id));
  request.expected->holder = re_test::must_parse<entl::TenantId>("tenant-z");
  request.requested = Quantity::make(Unit::kBytes, 11u).value();
  RE_CHECK_EQ(faults_of(must(store.verify(request), "verify")), std::string("tenant_mismatch unit_mismatch revoked"));
  request.requested = count(11u);
  RE_CHECK_EQ(faults_of(must(store.verify(request), "verify")),
              std::string("tenant_mismatch revoked quantity_exceeded"));
}

RE_TEST(contract, an_expired_record_is_first_not_yet_effective) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  const EntitlementId id = must(store.grant(grant_request("window", 10u)), "grant").primary_id;
  auto expire = request_for<entl::ExpireRequest>(store, id, "expire");
  expire.now = re_test::instant(1799999000);
  (void)must(store.expire(expire), "expire");
  RE_CHECK_EQ(faults_of(decide(store, id, re_test::instant(1699998000))), std::string("not_yet_effective expired"));
}

RE_TEST(contract, a_decision_names_the_requested_quantity) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  entl::VerifyRequest request;
  request.id = must(store.grant(grant_request("requested", 10u)), "grant").primary_id;
  request.now = re_test::instant(1700001000);
  request.requested = count(7u);
  const entl::VerificationDecision decision = must(store.verify(request), "verify");
  RE_CHECK(decision.authorized);
  RE_CHECK(decision.requested == request.requested);
  RE_CHECK(decision.to_string().find("requested=7 count") != std::string::npos);
}

RE_TEST(contract, a_token_of_an_older_revision_hides_no_fault) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  const EntitlementId id = must(store.grant(grant_request("token", 10u)), "grant").primary_id;
  const entl::EntitlementToken token = must(store.issue_token(id), "issue");
  revoke(store, id, "revoke");
  RE_CHECK_EQ(faults_of(decide_token(store, token)), std::string("stale_binding revoked"));
  auto fence = publication(store, "epoch", 1u);
  fence.advance_epoch = true;
  (void)must(store.update_authority(fence), "advance");
  const entl::VerificationDecision decision = decide_token(store, token);
  RE_CHECK_EQ(faults_of(decision), std::string("stale_epoch stale_binding revoked"));
  RE_CHECK(decision.stale);
}

RE_TEST(contract, a_token_with_other_contents_is_refused) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  const EntitlementId id = must(store.grant(grant_request("contents", 10u)), "grant").primary_id;
  entl::Entitlement other = record_of(store, id);
  RE_CHECK(decide_token(store, entl::EntitlementToken::issue(other)).authorized);
  // The same revision of the same record, as another ledger holds it.
  other.granted = count(1000u);
  other.remaining = count(1000u);
  const entl::VerificationDecision decision = decide_token(store, entl::EntitlementToken::issue(other));
  RE_CHECK(!decision.authorized);
  RE_CHECK_EQ(faults_of(decision), std::string("stale_binding"));
}

RE_TEST(contract, a_cascade_follows_a_reissued_delegate) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  const EntitlementId parent = must(store.grant(grant_request("parent", 100u)), "grant").primary_id;
  const EntitlementId child = hand_on(store, parent, "delegate", TransferMode::kDelegate, 40u);
  const EntitlementId successor = reissue(store, child, "reissue");
  const EntitlementId split = hand_on(store, successor, "split", TransferMode::kSplit, 10u, "tenant-c");
  revoke(store, parent, "revoke");
  expect_state(store, successor, EntitlementState::kRevoked, "the reissued delegate");
  expect_state(store, split, EntitlementState::kActive, "the independent split");
  RE_CHECK(!decide(store, successor).authorized);
}

RE_TEST(contract, a_cascade_passes_a_delegate_that_ended) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  const EntitlementId parent = must(store.grant(grant_request("parent", 100u)), "grant").primary_id;
  const EntitlementId child = hand_on(store, parent, "delegate", TransferMode::kDelegate, 40u);
  const EntitlementId grandchild = hand_on(store, child, "again", TransferMode::kDelegate, 10u, "tenant-c");
  revoke(store, child, "revoke-child", false);
  expect_state(store, grandchild, EntitlementState::kActive, "the grandchild before the cascade");
  revoke(store, parent, "revoke-parent");
  expect_state(store, grandchild, EntitlementState::kRevoked, "the grandchild");
}

RE_TEST(contract, a_cascade_takes_a_merge_of_delegates) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  const EntitlementId parent = must(store.grant(grant_request("parent", 100u)), "grant").primary_id;
  const EntitlementId first = hand_on(store, parent, "first", TransferMode::kDelegate, 10u);
  const EntitlementId second = hand_on(store, parent, "second", TransferMode::kDelegate, 20u);
  const EntitlementId merged = merge(store, first, second, "merge");
  auto request = request_for<entl::RevokeRequest>(store, parent, "revoke");
  request.now = record_of(store, merged).created_at;
  (void)must(store.revoke(request), "revoke");
  expect_state(store, merged, EntitlementState::kRevoked, "the merge of two delegates");
}

RE_TEST(contract, an_older_generation_revives_no_grant) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  (void)must(store.update_authority(publication(store, "one", 1u)), "generation 1");
  const EntitlementId id = must(store.grant(grant_request("bound", 10u)), "grant").primary_id;
  (void)must(store.update_authority(publication(store, "two", 2u)), "generation 2");
  RE_CHECK_EQ(faults_of(decide(store, id)), std::string("stale_binding"));
  expect_refusal(store.update_authority(publication(store, "late", 1u)), ErrorCode::kConflict,
                 "a publication that goes back");
  RE_CHECK_EQ(faults_of(decide(store, id)), std::string("stale_binding"));
  // Together with a new control incarnation the grant stays fenced.
  auto restart = publication(store, "restart", 1u);
  restart.advance_epoch = true;
  (void)must(store.update_authority(restart), "generation 1 of a new epoch");
  RE_CHECK_EQ(faults_of(decide(store, id)), std::string("stale_epoch"));
}

RE_TEST(contract, a_request_without_an_identity_is_refused) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  entl::GrantRequest grant = grant_request("nameless", 10u);
  grant.request_id = entl::RequestId{};
  expect_refusal(store.grant(grant), ErrorCode::kMissingField, "a grant without a request identity");
  RE_CHECK_EQ(store.stats().entitlement_count, std::size_t{0});
}

RE_TEST(contract, a_retry_is_answered_before_the_evidence_rule) {
  re_test::TempDirectory directory("contract-evidence");
  entl::StoreOpenOptions options = re_test::test_options(directory.path());
  options.require_admission_evidence = false;
  entl::GrantRequest grant = grant_request("no-evidence", 10u);
  grant.admission_decision_digest = entl::Sha256Digest{};
  EntitlementId id;
  {
    const auto store = must(entl::Store::open(options), "open");
    publish_first(*store);
    id = must(store->grant(grant), "grant without evidence").primary_id;
  }
  options.require_admission_evidence = true;
  const auto store = must(entl::Store::open(options), "reopen");
  const entl::MutationOutcome retry = must(store->grant(grant), "the retry");
  RE_CHECK(retry.replayed);
  RE_CHECK_EQ(retry.primary_id.to_hex(), id.to_hex());
  grant.request_id = re_test::request_id("another");
  expect_refusal(store->grant(grant), ErrorCode::kMissingAdmissionEvidence, "a new grant without evidence");
}

RE_TEST(contract, an_event_describes_the_state_it_committed) {
  re_test::TempDirectory directory("contract-events");
  std::vector<entl::Event> events;
  entl::StoreOpenOptions options = re_test::test_options(directory.path());
  options.event_sink = [&events](const entl::Event& event) { events.push_back(event); };
  {
    const auto store = must(entl::Store::open(options), "open");
    auto advance = publication(*store, "publish", 1u);
    advance.advance_epoch = true;
    (void)must(store->update_authority(advance), "publish");
    RE_REQUIRE(!events.empty());
    RE_CHECK_EQ(events.back().detail, std::string("revision=2 epoch=2"));
    (void)must(store->grant(grant_request("live", 10u)), "grant");
  }
  events.clear();
  options.fence_live_authority_on_open = true;
  const auto store = must(entl::Store::open(options), "reopen");
  const auto fenced = std::find_if(events.begin(), events.end(), [](const entl::Event& event) {
    return event.kind == entl::EventKind::kFencedOnOpen;
  });
  RE_REQUIRE(fenced != events.end());
  RE_CHECK_EQ(fenced->detail, std::string("epoch=2->3"));
  RE_CHECK_EQ(fenced->commit_seq.value(), store->commit_seq().value());
}

RE_TEST(contract, only_authority_that_can_be_used_counts_as_live) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  (void)must(store.update_authority(publication(store, "one", 1u)), "generation 1");
  const EntitlementId id = must(store.grant(grant_request("first", 10u)), "grant").primary_id;
  entl::GrantRequest epoch_only = grant_request("second", 10u);
  epoch_only.fence = entl::FenceMask::control_epoch_only();
  (void)must(store.grant(epoch_only), "grant");
  RE_CHECK_EQ(store.stats().live_count, std::size_t{2});
  (void)must(store.suspend(request_for<entl::SuspendRequest>(store, id, "suspend")), "suspend");
  RE_CHECK_EQ(store.stats().live_count, std::size_t{1});
  (void)must(store.resume(request_for<entl::ResumeRequest>(store, id, "resume")), "resume");
  (void)must(store.update_authority(publication(store, "two", 2u)), "generation 2");
  RE_CHECK_EQ(store.stats().live_count, std::size_t{1});
  RE_CHECK_EQ(store.stats().terminal_count, std::size_t{0});
}

RE_TEST(contract, a_live_listing_needs_an_instant) {
  StoreFixture fixture;
  entl::Store& store = fixture.store();
  publish_first(store);
  (void)must(store.grant(grant_request("listed", 10u)), "grant");
  entl::ListFilter filter;
  filter.live_only = true;
  expect_refusal(store.list(filter), ErrorCode::kInvalidTimestamp, "a live listing without an instant");
  filter.now = re_test::instant(1700001000);
  RE_CHECK_EQ(must(store.list(filter), "list").size(), std::size_t{1});
}

RE_TEST(contract, a_grant_may_be_bound_to_the_bootstrap_snapshot) {
  re_test::TempDirectory directory("contract-bootstrap");
  EntitlementId id;
  {
    const auto store = must(re_test::open_store_at(directory.path(), true), "open");
    id = must(store->grant(grant_request("bootstrap", 10u)), "a grant before the first publication").primary_id;
    RE_CHECK(decide(*store, id).authorized);
    (void)must(store->compact(), "compact");
  }
  const auto store = must(re_test::open_store_at(directory.path(), false, true), "reopen, fencing");
  RE_CHECK_EQ(faults_of(decide(*store, id)), std::string("stale_epoch"));
  (void)must(store->update_authority(publication(*store, "first", 1u)), "publish");
  RE_CHECK_EQ(faults_of(decide(*store, id)), std::string("stale_epoch stale_binding"));
}
