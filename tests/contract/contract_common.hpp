// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// Small steps the contract programs share.
#ifndef RESOURCE_ENTITLEMENT_TESTS_CONTRACT_COMMON_HPP
#define RESOURCE_ENTITLEMENT_TESTS_CONTRACT_COMMON_HPP

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "harness.hpp"
#include "resource_entitlement/store.hpp"
#include "resource_entitlement/token.hpp"
#include "test_support.hpp"

namespace contract {

using entl::EntitlementId;
using entl::ErrorCode;
using entl::Quantity;
using entl::Revision;
using entl::TransferMode;
using entl::Unit;

inline Quantity count(std::uint64_t units) { return Quantity::make(Unit::kCount, units).value(); }

inline entl::ActorId actor() { return re_test::must_parse<entl::ActorId>("operator-1"); }

/// Fails with the two names when \p seen is not \p wanted.
inline void expect_code(ErrorCode seen, ErrorCode wanted, const std::string& what) {
  if (seen != wanted) {
    RE_FAIL(what + ": " + entl::error_code_name(seen) + ", expected " + entl::error_code_name(wanted));
  }
}

template <class T>
void expect_refusal(const entl::Result<T>& result, ErrorCode wanted, const std::string& what) {
  expect_code(result.has_value() ? ErrorCode::kOk : result.error().code(), wanted, what);
}

/// The value, or the end of the case with the refusal as its reason.
template <class T>
T must(entl::Result<T> result, const std::string& what) {
  if (!result.has_value()) {
    throw re_test::AbortTest(what + ": " + result.error().to_string());
  }
  return std::move(result).value();
}

inline entl::Entitlement record_of(const entl::Store& store, const EntitlementId& id) {
  return must(store.get(id), "get");
}

inline entl::GrantRequest grant_request(std::string_view seed, std::uint64_t units) {
  entl::GrantRequest grant;
  grant.request_id = re_test::request_id(seed);
  grant.now = re_test::instant(1700000100);
  grant.holder = re_test::must_parse<entl::TenantId>("tenant-a");
  grant.service = re_test::must_parse<entl::ServiceId>("inference");
  grant.service_class = re_test::must_parse<entl::ServiceClassId>("gold");
  grant.scope.facility = re_test::must_parse<entl::FacilityId>("dc-1");
  grant.scope.resource_type = re_test::must_parse<entl::ResourceTypeId>("accelerator");
  grant.scope.scope = re_test::must_parse<entl::ResourceScopeId>("scope-a");
  grant.unit = Unit::kCount;
  grant.quantity = count(units);
  grant.effective_from = re_test::instant(1699999000);
  grant.expires_at = re_test::instant(1799999000);
  grant.admission_decision_digest = re_test::digest_of(seed);
  grant.fence = entl::FenceMask::standard();
  grant.actor = actor();
  return grant;
}

/// A mutation of \p id at its current revision, one second after its last one.
template <class Request>
Request request_for(const entl::Store& store, const EntitlementId& id, std::string_view seed) {
  const entl::Entitlement record = record_of(store, id);
  Request request;
  request.request_id = re_test::request_id(seed);
  request.now = record.updated_at.checked_add_nanos(1000000000).value();
  request.id = id;
  request.expected_revision = record.revision;
  request.actor = actor();
  return request;
}

inline EntitlementId hand_on(entl::Store& store, const EntitlementId& id, std::string_view seed, TransferMode mode,
                             std::uint64_t units, std::string_view target = "tenant-b") {
  const entl::Entitlement record = record_of(store, id);
  entl::TransferRequest request;
  request.request_id = re_test::request_id(seed);
  request.now = record.updated_at.checked_add_nanos(1000000000).value();
  request.source = id;
  request.expected_revision = record.revision;
  request.mode = mode;
  request.target_holder = re_test::must_parse<entl::TenantId>(target);
  if (mode != TransferMode::kMove) {
    request.quantity = count(units);
  }
  request.priority = record.priority;
  request.actor = actor();
  return must(store.transfer(request), std::string(seed)).primary_id;
}

inline void revoke(entl::Store& store, const EntitlementId& id, std::string_view seed, bool cascade = true) {
  auto request = request_for<entl::RevokeRequest>(store, id, seed);
  request.cascade_delegated_children = cascade;
  (void)must(store.revoke(request), std::string(seed));
}

inline EntitlementId reissue(entl::Store& store, const EntitlementId& id, std::string_view seed) {
  return must(store.reissue(request_for<entl::ReissueRequest>(store, id, seed)), std::string(seed)).primary_id;
}

inline EntitlementId merge(entl::Store& store, const EntitlementId& first, const EntitlementId& second,
                           std::string_view seed) {
  entl::MergeRequest request;
  request.request_id = re_test::request_id(seed);
  request.now = re_test::instant(1700000900);
  request.first = first;
  request.first_expected_revision = record_of(store, first).revision;
  request.second = second;
  request.second_expected_revision = record_of(store, second).revision;
  request.actor = actor();
  return must(store.merge(request), std::string(seed)).primary_id;
}

inline entl::AuthorityUpdateRequest publication(const entl::Store& store, std::string_view seed,
                                                std::uint64_t capacity_generation) {
  return re_test::authority_request(seed, re_test::instant(1700000050), store.authority().revision,
                                    capacity_generation);
}

/// Publishes generation 1, as a store in use has it.
inline void publish_first(entl::Store& store) {
  (void)must(store.update_authority(publication(store, "first-publication", 1u)), "publish");
}

inline entl::VerificationDecision decide(const entl::Store& store, const EntitlementId& id,
                                         entl::Timestamp now = re_test::instant(1700001000)) {
  entl::VerifyRequest request;
  request.id = id;
  request.now = now;
  return must(store.verify(request), "verify");
}

inline std::string faults_of(const entl::VerificationDecision& decision) {
  std::string text = entl::error_code_name(decision.primary);
  for (const ErrorCode code : decision.secondary_faults) {
    text += std::string(" ") + entl::error_code_name(code);
  }
  return text;
}

}  // namespace contract

#endif  // RESOURCE_ENTITLEMENT_TESTS_CONTRACT_COMMON_HPP
