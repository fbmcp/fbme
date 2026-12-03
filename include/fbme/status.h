// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Error reporting for fbme. The library never throws: every operation that
// can fail returns a Status or a Result<T>.

#ifndef FBME_INCLUDE_FBME_STATUS_H_
#define FBME_INCLUDE_FBME_STATUS_H_

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include "fbme/export.h"

namespace fbme {

enum class StatusCode : uint8_t {
  kOk = 0,
  kInvalidArgument,
  kOutOfMemory,
  kTruncated,
  kBadSignature,
  kBadHuffmanTable,
  kCrcMismatch,
  kCabChecksumMismatch,
  kUnsupported,
  kEncrypted,
  kPathRejected,
  kLimitExceeded,
  kMissingCabinet,
  kSkippedKindMismatch,
  kNoInnerArchive,
  kDirectoryMismatch,
  kCancelled,
  kBusy,
  kIo,
  kCorruptData,    // Compressed data is invalid.
  kAlreadyExists,  // Folder output: the output path is taken.
  kLicenseMissing,
  kLicenseInvalid,
  kLicenseExpired,
};

// Short, stable name of a code, for example "CrcMismatch".
FBME_API std::string_view StatusCodeName(StatusCode code);

// A status code plus an optional detail value. The meaning of `detail`
// depends on the code: the OS error number for kIo, the compression method
// for kUnsupported, and 0 otherwise.
class Status {
 public:
  constexpr Status() = default;
  constexpr explicit Status(StatusCode code, int64_t detail = 0)
      : code_(code), detail_(detail) {}

  static constexpr Status Ok() { return Status(); }

  constexpr bool ok() const { return code_ == StatusCode::kOk; }
  constexpr StatusCode code() const { return code_; }
  constexpr int64_t detail() const { return detail_; }

  friend constexpr bool operator==(const Status&, const Status&) = default;

 private:
  StatusCode code_ = StatusCode::kOk;
  int64_t detail_ = 0;
};

// Either a value or a non-OK Status.
template <typename T>
class [[nodiscard]] Result {
 public:
  // Implicit on purpose, so functions can `return value;` or `return status;`.
  Result(T value) : value_(std::move(value)) {}  // NOLINT
  Result(Status status) : status_(status) {}     // NOLINT

  bool ok() const { return status_.ok(); }
  const Status& status() const { return status_; }

  // Calling these on a non-OK result is a programming error, so they do not
  // check (the check would cost a branch on every access).
  // NOLINTBEGIN(bugprone-unchecked-optional-access)
  T& value() & { return *value_; }
  const T& value() const& { return *value_; }
  T&& value() && { return std::move(*value_); }
  T* operator->() { return &*value_; }
  const T* operator->() const { return &*value_; }
  T& operator*() & { return *value_; }
  // NOLINTEND(bugprone-unchecked-optional-access)

 private:
  Status status_;
  std::optional<T> value_;
};

}  // namespace fbme

#endif  // FBME_INCLUDE_FBME_STATUS_H_
