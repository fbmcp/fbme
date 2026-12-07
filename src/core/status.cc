// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "fbme/status.h"

#include "fbme/fbme.h"

namespace fbme {

std::string_view StatusCodeName(StatusCode code) {
  switch (code) {
    case StatusCode::kOk:
      return "Ok";
    case StatusCode::kInvalidArgument:
      return "InvalidArgument";
    case StatusCode::kOutOfMemory:
      return "OutOfMemory";
    case StatusCode::kTruncated:
      return "Truncated";
    case StatusCode::kBadSignature:
      return "BadSignature";
    case StatusCode::kBadHuffmanTable:
      return "BadHuffmanTable";
    case StatusCode::kCrcMismatch:
      return "CrcMismatch";
    case StatusCode::kCabChecksumMismatch:
      return "CabChecksumMismatch";
    case StatusCode::kUnsupported:
      return "Unsupported";
    case StatusCode::kEncrypted:
      return "Encrypted";
    case StatusCode::kPathRejected:
      return "PathRejected";
    case StatusCode::kLimitExceeded:
      return "LimitExceeded";
    case StatusCode::kMissingCabinet:
      return "MissingCabinet";
    case StatusCode::kSkippedKindMismatch:
      return "SkippedKindMismatch";
    case StatusCode::kNoInnerArchive:
      return "NoInnerArchive";
    case StatusCode::kDirectoryMismatch:
      return "DirectoryMismatch";
    case StatusCode::kCancelled:
      return "Cancelled";
    case StatusCode::kBusy:
      return "Busy";
    case StatusCode::kIo:
      return "Io";
    case StatusCode::kCorruptData:
      return "CorruptData";
    case StatusCode::kAlreadyExists:
      return "AlreadyExists";
    case StatusCode::kLicenseMissing:
      return "LicenseMissing";
    case StatusCode::kLicenseInvalid:
      return "LicenseInvalid";
    case StatusCode::kLicenseExpired:
      return "LicenseExpired";
  }
  return "Unknown";
}

std::string_view Version() { return "3.0.0"; }

}  // namespace fbme
