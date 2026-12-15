// R3 RED->GREEN regression suite: ESP8266 OTA incomplete download (451136/538272) when peer
// ignores MFLN 16384/512 on GITHUB_COM/GITHUB_ASSETS:
// - Drains BearSSL buffered RX before breaking on !connected() (sampling connected() before available())
// - Logs BearSSL last error (getLastSSLError()) on stream drop / incomplete download
// - Bounded HTTP Range: bytes=<done>- resume with strict 206 + Content-Range + ETag + SHA-256 continuity
// - Schedules fast retry (s_readFailed = true) on incomplete download instead of waiting 6 hours
// - Preserves LittleFS syncIdentityBackup()/flushAndUnmount() and minerKey/Wi-Fi survival
#include <unity.h>

#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ota_heap_budget.h"
#include "ota_stage_guard.h"
#include "sha256.h"
#include "tls_sizing.h"

#if __has_include("ota_download_resume.h")
#include "ota_download_resume.h"
#define FRY_HAS_OTA_DOWNLOAD_RESUME_H 1
#else
#define FRY_HAS_OTA_DOWNLOAD_RESUME_H 0
#endif

namespace {

bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path.c_str(), std::ios::in | std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return !out.empty();
}

bool loadOtaClient(std::string& out) {
  const char* prefixes[] = {"", "./", "../", "../../", "../../../"};
  for (const char* p : prefixes) {
    if (readFile(std::string(p) + "src/core/ota_client.cpp", out)) return true;
  }
  return false;
}

#if FRY_HAS_OTA_DOWNLOAD_RESUME_H
// Simulates BearSSL WiFiClientSecure where connected() drops to false once the server's TCP FIN arrives,
// even while decrypted/queued bytes are still readable via available()/read().
struct FakeBearSslConn {
  const std::vector<uint8_t>& data;
  size_t pos = 0;
  size_t stopAt = 0;       // simulated drop offset (<= data.size())
  size_t finBefore = 0;    // offset where TCP FIN arrives while remaining bytes up to stopAt stay buffered
  size_t chunkMax = 1024;
  uint32_t now = 1000;
  bool connectedCalledBeforeAvail = true;
  bool lastCallWasConnected = false;

  bool connected() {
    lastCallWasConnected = true;
    return pos < finBefore;
  }
  int available() {
    if (!lastCallWasConnected && pos >= finBefore && pos < stopAt) {
      connectedCalledBeforeAvail = false;
    }
    lastCallWasConnected = false;
    if (pos >= stopAt) return 0;
    const size_t rem = stopAt - pos;
    return static_cast<int>(rem > chunkMax ? chunkMax : rem);
  }
  int read(uint8_t* dst, size_t n) {
    if (pos >= stopAt) return 0;
    size_t take = stopAt - pos;
    if (take > n) take = n;
    memcpy(dst, data.data() + pos, take);
    pos += take;
    return static_cast<int>(take);
  }
  uint32_t nowMs() { return now; }
  void idle() { now += 1; }
};

struct FakeUpdater {
  std::vector<uint8_t> written;
  size_t expectedSize = 0;
  bool staged = false;
  bool discarded = false;

  void begin(size_t total) {
    written.clear();
    written.reserve(total);
    expectedSize = total;
    staged = false;
    discarded = false;
  }
  size_t write(const uint8_t* p, size_t n) {
    written.insert(written.end(), p, p + n);
    return n;
  }
  bool end(bool commit) {
    if (commit && written.size() == expectedSize) {
      staged = true;
      return true;
    }
    discarded = true;
    return false;
  }
};

struct ShaAndUpdaterSink {
  fry::Sha256& sha;
  fry::HeldTailWriter<FakeUpdater>& upd;
  bool write(uint8_t* buf, size_t n) {
    sha.update(buf, n);
    return upd.write(buf, n);
  }
};
#endif

void test_r3_bearssl_drain_and_451136_to_538272_range_resume_sha256_continuity() {
#if FRY_HAS_OTA_DOWNLOAD_RESUME_H
  // 1. Range header formatting & strict Content-Range parsing.
  char hdr[40];
  TEST_ASSERT_TRUE(fry::formatRangeHeader(451136u, hdr, sizeof(hdr)));
  TEST_ASSERT_EQUAL_STRING("bytes=451136-", hdr);

  size_t s = 0, e = 0, t = 0;
  TEST_ASSERT_TRUE(fry::parseContentRange("bytes 451136-538271/538272", s, e, t));
  TEST_ASSERT_EQUAL_UINT(451136u, s);
  TEST_ASSERT_EQUAL_UINT(538271u, e);
  TEST_ASSERT_EQUAL_UINT(538272u, t);

  // Reject malformed / wildcard / reversed Content-Range values.
  TEST_ASSERT_FALSE(fry::parseContentRange("", s, e, t));
  TEST_ASSERT_FALSE(fry::parseContentRange("bytes */538272", s, e, t));
  TEST_ASSERT_FALSE(fry::parseContentRange("bytes 500-400/538272", s, e, t));
  TEST_ASSERT_FALSE(fry::parseContentRange("bytes 0-538272/538272", s, e, t));
  TEST_ASSERT_FALSE(fry::parseContentRange("items 0-10/20", s, e, t));

  // 2. Strict 206 + Content-Range + Content-Length + ETag validation (fail-closed).
  TEST_ASSERT_TRUE(fry::validateResumeResponse(206, "bytes 451136-538271/538272", 87136,
                                               "\"abc123\"", "\"abc123\"", 451136u, 538272u));
  // Server ignored Range and returned 200 -> MUST reject!
  TEST_ASSERT_FALSE(fry::validateResumeResponse(200, "", 538272, "\"abc123\"", "\"abc123\"", 451136u, 538272u));
  // Wrong offset -> MUST reject!
  TEST_ASSERT_FALSE(fry::validateResumeResponse(206, "bytes 451135-538271/538272", 87137,
                                                "\"abc123\"", "\"abc123\"", 451136u, 538272u));
  // Wrong total -> MUST reject!
  TEST_ASSERT_FALSE(fry::validateResumeResponse(206, "bytes 451136-538272/538273", 87137,
                                                "\"abc123\"", "\"abc123\"", 451136u, 538272u));
  // ETag changed (new release uploaded mid-download) -> MUST reject!
  TEST_ASSERT_FALSE(fry::validateResumeResponse(206, "bytes 451136-538271/538272", 87136,
                                                "\"abc123\"", "\"def456\"", 451136u, 538272u));
  // Initial ETag present, resumed ETag missing -> MUST reject!
  TEST_ASSERT_FALSE(fry::validateResumeResponse(206, "bytes 451136-538271/538272", 87136,
                                                "\"abc123\"", "", 451136u, 538272u));
  // Content-Length mismatch, unsized (-1 / chunked), or zero (0) -> MUST reject fail-closed (HIGH-4)!
  TEST_ASSERT_FALSE(fry::validateResumeResponse(206, "bytes 451136-538271/538272", 87000,
                                                "\"abc123\"", "\"abc123\"", 451136u, 538272u));
  TEST_ASSERT_FALSE_MESSAGE(fry::validateResumeResponse(206, "bytes 451136-538271/538272", -1,
                                                        "\"abc123\"", "\"abc123\"", 451136u, 538272u),
                            "HIGH-4 RED: unsized/chunked HTTP 206 (contentLength == -1) must be rejected fail-closed");
  TEST_ASSERT_FALSE_MESSAGE(fry::validateResumeResponse(206, "bytes 451136-538271/538272", 0,
                                                        "\"abc123\"", "\"abc123\"", 451136u, 538272u),
                            "HIGH-4 RED: zero Content-Length HTTP 206 must be rejected fail-closed");

  // CRIT-1: Resume heap floor calculation against ota_heap_budget.h (4104 B Updater buffer already resident).
#if defined(FRY_OTA_RESUME_FLOOR_API)
  TEST_ASSERT_EQUAL_UINT32(4104u, fry::kOtaUpdaterBufferBytes);
  const uint32_t resGateFree = fry::otaResumeGateBytes(fry::ota_heap::kDownloadGateFree);
  const uint32_t resGateBlk = fry::otaResumeGateBytes(fry::ota_heap::kDownloadGateBlock);
  TEST_ASSERT_EQUAL_UINT32(fry::ota_heap::kDownloadGateFree - 4104u, resGateFree);
  TEST_ASSERT_EQUAL_UINT32(fry::ota_heap::kDownloadGateBlock - 4104u, resGateBlk);
  const fry::TlsFloors f = fry::tlsFloorsAtBegin(resGateFree, resGateBlk, /*peerMightHonourMfln=*/false);
  // Post-ctor resume floor must still guarantee session + 1 KB download buffer + 4096 B safety margin.
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(fry::ota_heap::kDownloadSessionBlkTaken + (1024u + 8u) + fry::ota_heap::kMarginBytes,
                                      f.block);
  TEST_ASSERT_EQUAL_UINT32(fry::ota_heap::kDownloadNeedFree - 4104u + fry::ota_heap::kMarginBytes, f.freeTotal);
  // Saturates safely at 0 on tiny inputs.
  TEST_ASSERT_EQUAL_UINT32(0u, fry::otaResumeGateBytes(100u));
#else
  TEST_FAIL_MESSAGE("CRIT-1 RED: ota_download_resume.h missing FRY_OTA_RESUME_FLOOR_API (otaResumeGateBytes)");
#endif

  // 3. Full 538,272-byte firmware stream: drops at 451,136 (after BearSSL FIN arrives early at 440,000),
  //    drains all buffered RX through 451,136, resumes 451,136..538,272 via Range 206, and passes SHA-256!
  constexpr size_t kTotal = 538272u;
  constexpr size_t kDrop = 451136u;
  std::vector<uint8_t> image(kTotal);
  for (size_t i = 0; i < kTotal; i++) {
    image[i] = static_cast<uint8_t>((i * 131u + (i >> 8) * 17u + 0x5Au) & 0xFFu);
  }
  uint8_t wantDigest[32];
  fry::Sha256::hash(image.data(), image.size(), wantDigest);

  FakeUpdater updater;
  updater.begin(kTotal);
  fry::HeldTailWriter<FakeUpdater> held(updater, kTotal);
  fry::Sha256 sha;
  ShaAndUpdaterSink sink{sha, held};
  uint8_t buf[1024];
  size_t done = 0;

  // Leg 1: FIN arrives at 440,000 while BearSSL still has 11,136 buffered bytes up to 451,136.
  FakeBearSslConn leg1{image, 0, kDrop, 440000u, 1024u, 1000u};
  const fry::DownloadStreamResult r1 = fry::readDownloadChunkLoop(leg1, sink, buf, sizeof(buf), kTotal, done, 20000u);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)fry::DownloadStreamResult::Closed, (uint8_t)r1);
  TEST_ASSERT_EQUAL_UINT_MESSAGE(kDrop, done, "must drain all BearSSL buffered RX bytes after FIN before stopping");
  TEST_ASSERT_TRUE(leg1.connectedCalledBeforeAvail);

  // Leg 2: HTTP 206 Range: bytes=451136- delivers remaining 87,136 bytes (with FIN early at 530,000).
  TEST_ASSERT_TRUE(fry::validateResumeResponse(206, "bytes 451136-538271/538272", static_cast<int>(kTotal - kDrop),
                                               "\"v0437\"", "\"v0437\"", done, kTotal));
  FakeBearSslConn leg2{image, done, kTotal, 530000u, 1024u, 2000u};
  const fry::DownloadStreamResult r2 = fry::readDownloadChunkLoop(leg2, sink, buf, sizeof(buf), kTotal, done, 20000u);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)fry::DownloadStreamResult::Ok, (uint8_t)r2);
  TEST_ASSERT_EQUAL_UINT(kTotal, done);

  uint8_t gotDigest[32];
  sha.finish(gotDigest);
  TEST_ASSERT_EQUAL_MEMORY(wantDigest, gotDigest, 32);
  TEST_ASSERT_TRUE(held.commit());
  TEST_ASSERT_TRUE(updater.staged);
  TEST_ASSERT_EQUAL_UINT(kTotal, updater.written.size());
  TEST_ASSERT_EQUAL_MEMORY(image.data(), updater.written.data(), kTotal);

  // 4. Tampered resumed tail MUST fail SHA-256 and HeldTailWriter::discard() MUST stage nothing.
  std::vector<uint8_t> tampered = image;
  tampered[kDrop + 123] ^= 0xFFu;
  FakeUpdater badUpd;
  badUpd.begin(kTotal);
  fry::HeldTailWriter<FakeUpdater> badHeld(badUpd, kTotal);
  fry::Sha256 badSha;
  ShaAndUpdaterSink badSink{badSha, badHeld};
  size_t badDone = 0;
  FakeBearSslConn badLeg1{image, 0, kDrop, kDrop, 1024u, 1000u};
  TEST_ASSERT_EQUAL_UINT8((uint8_t)fry::DownloadStreamResult::Closed,
                          (uint8_t)fry::readDownloadChunkLoop(badLeg1, badSink, buf, sizeof(buf), kTotal, badDone, 20000u));
  FakeBearSslConn badLeg2{tampered, badDone, kTotal, kTotal, 1024u, 2000u};
  TEST_ASSERT_EQUAL_UINT8((uint8_t)fry::DownloadStreamResult::Ok,
                          (uint8_t)fry::readDownloadChunkLoop(badLeg2, badSink, buf, sizeof(buf), kTotal, badDone, 20000u));
  uint8_t badDigest[32];
  badSha.finish(badDigest);
  TEST_ASSERT_TRUE(memcmp(wantDigest, badDigest, 32) != 0);
  badHeld.discard();
  TEST_ASSERT_FALSE(badUpd.staged);
  TEST_ASSERT_TRUE(badUpd.discarded);
#else
  TEST_FAIL_MESSAGE("R3 RED: lib/fry_core/ota_download_resume.h missing (no BearSSL RX drain or Range 206 resume)");
#endif
}

void test_r3_ota_client_source_wires_drain_ssl_error_range_resume_fast_retry_and_littlefs() {
  std::string ota;
  TEST_ASSERT_TRUE_MESSAGE(loadOtaClient(ota), "cannot read src/core/ota_client.cpp");

  TEST_ASSERT_TRUE_MESSAGE(ota.find("ota_download_resume.h") != std::string::npos,
                           "R3 RED: ota_client.cpp must include ota_download_resume.h");
  TEST_ASSERT_TRUE_MESSAGE(ota.find("fry::readDownloadChunkLoop(") != std::string::npos,
                           "R3 RED: ota_client.cpp must use fry::readDownloadChunkLoop (connected before available + block read)");
  TEST_ASSERT_TRUE_MESSAGE(ota.find("stream->readBytes(") == std::string::npos,
                           "R3 RED: ota_client.cpp must replace byte-by-byte stream->readBytes with block stream->read");
  TEST_ASSERT_TRUE_MESSAGE(ota.find("fry::validateResumeResponse(") != std::string::npos,
                           "R3 RED: ota_client.cpp must validate HTTP 206 Range + ETag continuity on resume");
  TEST_ASSERT_TRUE_MESSAGE(ota.find("fry::kOtaMaxRangeResumes") != std::string::npos,
                           "R3 RED: ota_client.cpp must bound Range resume attempts via kOtaMaxRangeResumes");

  const size_t incPos = ota.find("ota: incomplete download");
  TEST_ASSERT_TRUE(incPos != std::string::npos);
  const std::string incBlock = ota.substr(incPos, 350);
  TEST_ASSERT_TRUE_MESSAGE(incBlock.find("getLastSSLError()") != std::string::npos,
                           "R3 RED: incomplete download must log BearSSL getLastSSLError()");
  TEST_ASSERT_TRUE_MESSAGE(incBlock.find("s_readFailed = 1;") != std::string::npos ||
                               incBlock.find("s_readFailed = true;") != std::string::npos,
                           "R3 RED: incomplete download must set s_readFailed for fast bounded retry");

  // LittleFS survival contract remains intact before ESP.restart().
  const size_t commitPos = ota.find("if (!upd.commit())");
  TEST_ASSERT_TRUE(commitPos != std::string::npos);
  const std::string tail = ota.substr(commitPos, 700);
  TEST_ASSERT_TRUE(tail.find("PrefsStore::syncIdentityBackup();") != std::string::npos);
  TEST_ASSERT_TRUE(tail.find("PrefsStore::flushAndUnmount();") != std::string::npos);

  // CRIT-1: DigestWork allocated BEFORE otaBeginUrl (never fragments BearSSL region), resume settles
  // closing PCBs only (never pre-ctor s_blkAtCheckStart), and http_tls applies otaResumeGateBytes().
  const size_t dlPos = ota.find("bool downloadAndApply(");
  TEST_ASSERT_TRUE(dlPos != std::string::npos);
  const size_t digestAlloc = ota.find("new (std::nothrow) DigestWork()", dlPos);
  const size_t firstBegin = ota.find("otaBeginUrl(http, sec, plain, url, /*smallReply=*/false)", dlPos);
  TEST_ASSERT_TRUE_MESSAGE(digestAlloc != std::string::npos && firstBegin != std::string::npos && digestAlloc < firstBegin,
                           "CRIT-1 RED: DigestWork must be allocated BEFORE otaBeginUrl() to avoid fragmenting BearSSL region");
  TEST_ASSERT_TRUE_MESSAGE(ota.find("settleAfterHop(s_blkAtCheckStart)") == std::string::npos,
                           "CRIT-1 RED: resume must NOT pass pre-ctor s_blkAtCheckStart to settleAfterHop()");
  TEST_ASSERT_TRUE_MESSAGE(ota.find("settleClosingOnly()") != std::string::npos,
                           "CRIT-1 RED: resume must wait for closing PCBs via settleClosingOnly()");
  TEST_ASSERT_TRUE_MESSAGE(ota.find("fry_http::setOtaResumeFloor(") != std::string::npos,
                           "CRIT-1 RED: resume path must engage fry_http::setOtaResumeFloor() for already-resident Updater buffer");

  std::string tlsSrc;
  const char* prefixes[] = {"", "./", "../", "../../", "../../../"};
  bool loadedTls = false;
  for (const char* p : prefixes) {
    if (readFile(std::string(p) + "src/esp8266/http_tls.cpp", tlsSrc)) {
      loadedTls = true;
      break;
    }
  }
  TEST_ASSERT_TRUE(loadedTls);
  TEST_ASSERT_TRUE_MESSAGE(tlsSrc.find("fry::otaResumeGateBytes(") != std::string::npos,
                           "CRIT-1 RED: http_tls.cpp must apply fry::otaResumeGateBytes() when resume floor is active");

  // HIGH-2: No nested openValidatedResumeLeg frame wrapping GET(); unified getFollowingHops(rangeOffset = 0).
  TEST_ASSERT_TRUE_MESSAGE(ota.find("openValidatedResumeLeg(") == std::string::npos,
                           "HIGH-2 RED: openValidatedResumeLeg() adds extra stack frame during GET()");
  TEST_ASSERT_TRUE_MESSAGE(ota.find("size_t rangeOffset = 0") != std::string::npos,
                           "HIGH-2 RED: getFollowingHops() must accept optional size_t rangeOffset = 0");
  TEST_ASSERT_TRUE_MESSAGE(ota.find("prepareResumedLeg(") != std::string::npos,
                           "HIGH-2 RED: stop/rebuild/settle/begin must run in sequential prepareResumedLeg() before getFollowingHops()");
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_r3_bearssl_drain_and_451136_to_538272_range_resume_sha256_continuity);
  RUN_TEST(test_r3_ota_client_source_wires_drain_ssl_error_range_resume_fast_retry_and_littlefs);
  return UNITY_END();
}
