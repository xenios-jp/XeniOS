/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_TESTING_XEX_FIXTURE_H_
#define XENIA_CPU_TESTING_XEX_FIXTURE_H_

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "third_party/mbedtls/include/mbedtls/aes.h"
#include "third_party/mbedtls/include/mbedtls/sha1.h"
#include "xenia/base/byte_order.h"
#include "xenia/kernel/util/xex2_info.h"

namespace xe {
namespace cpu {
namespace testing {

inline void PutBE32(std::vector<uint8_t>& out, size_t at, uint32_t value) {
  xe::store_and_swap<uint32_t>(out.data() + at, value);
}

// A small unencrypted, uncompressed XEX2 built in memory, one page per page
// descriptor.
struct XexFixture {
  uint32_t base = 0x82000000;
  uint32_t page_size = 0x10000;
  uint32_t module_flags = XEX_MODULE_TITLE;
  uint32_t title_id = 0x4D5307E6;
  uint32_t version = 0x00000001;
  // A section type (XEX_SECTION_*) per page.
  std::vector<uint8_t> pages = {XEX_SECTION_READONLY_DATA, XEX_SECTION_CODE,
                                XEX_SECTION_CODE, XEX_SECTION_DATA};
  // Overrides the image size the security info gives, 0 for the pages'.
  uint32_t image_size = 0;
  bool image_base_header = true;
  // Import libraries: a name and the guest addresses of its records.
  struct Library {
    std::string name;
    std::vector<uint32_t> records;
  };
  std::vector<Library> imports;
  // The image, |pages| * |page_size| bytes; starts with MZ.
  std::vector<uint8_t> image;
  uint8_t aes_key[16] = {};
  // Bytes kept at kTailOffset in the headers, unread by the loader.
  static constexpr size_t kTailOffset = 0xC00;
  std::vector<uint8_t> header_tail;

  XexFixture() { ResizeImage(); }

  void ResizeImage() {
    image.assign(pages.size() * size_t(page_size), 0);
    for (size_t i = 0x200; i < image.size(); ++i) {
      image[i] = uint8_t(i * 7 + (i >> 9));
    }
    // A PE header the loader takes: no sections.
    auto le16 = [&](size_t at, uint16_t v) {
      image[at] = uint8_t(v);
      image[at + 1] = uint8_t(v >> 8);
    };
    le16(0, 0x5A4D);   // MZ
    le16(0x3C, 0x80);  // e_lfanew
    std::memcpy(image.data() + 0x80, "PE\0\0", 4);
    le16(0x84, 0x01F2);   // Machine: PowerPC big-endian
    le16(0x94, 224);      // SizeOfOptionalHeader
    le16(0x96, 0x0100);   // 32-bit machine
    le16(0x98, 0x010B);   // optional header magic
    le16(0x98 + 68, 14);  // subsystem: Xbox
  }

  // Writes an import record (type 0 variable, 1 thunk) at |address|.
  void PutRecord(uint32_t address, uint8_t type, uint16_t ordinal) {
    xe::store_and_swap<uint32_t>(image.data() + (address - base),
                                 (uint32_t(type) << 24) | ordinal);
  }

  std::vector<uint8_t> Headers() const {
    std::vector<uint8_t> h(0x1000, 0);
    // Optional headers, then their data.
    size_t count = 2 + (image_base_header ? 1 : 0) + (imports.empty() ? 0 : 1);
    size_t data = 0x18 + count * 8;
    size_t opt = 0x18;
    auto add = [&](uint32_t key, uint32_t value) {
      PutBE32(h, opt, key);
      PutBE32(h, opt + 4, value);
      opt += 8;
    };
    // File format: no encryption, no compression.
    const size_t format = data;
    PutBE32(h, format, 36);
    data += 36;
    add(XEX_HEADER_FILE_FORMAT_INFO, uint32_t(format));
    const size_t exec = data;
    PutBE32(h, exec + 4, version);
    PutBE32(h, exec + 8, version);
    PutBE32(h, exec + 12, title_id);
    data += 24;
    add(XEX_HEADER_EXECUTION_INFO, uint32_t(exec));
    if (image_base_header) {
      add(XEX_HEADER_IMAGE_BASE_ADDRESS, base);
    }
    if (!imports.empty()) {
      const size_t at = data;
      std::vector<uint8_t> strings;
      for (const auto& library : imports) {
        strings.insert(strings.end(), library.name.begin(), library.name.end());
        strings.push_back(0);
        while (strings.size() % 4) {
          strings.push_back(0);
        }
      }
      PutBE32(h, at + 4, uint32_t(strings.size()));
      PutBE32(h, at + 8, uint32_t(imports.size()));
      std::memcpy(h.data() + at + 12, strings.data(), strings.size());
      size_t p = at + 12 + strings.size();
      for (size_t i = 0; i < imports.size(); ++i) {
        const auto& library = imports[i];
        const uint32_t size = uint32_t(0x28 + 4 * library.records.size());
        PutBE32(h, p, size);
        h[p + 0x24] = 0;
        h[p + 0x25] = uint8_t(i);
        h[p + 0x26] = uint8_t(library.records.size() >> 8);
        h[p + 0x27] = uint8_t(library.records.size());
        for (size_t r = 0; r < library.records.size(); ++r) {
          PutBE32(h, p + 0x28 + 4 * r, library.records[r]);
        }
        p += size;
      }
      PutBE32(h, at, uint32_t(p - at));
      data = (p + 3) & ~size_t(3);
      add(XEX_HEADER_IMPORT_LIBRARIES, uint32_t(at));
    }
    // Security info, with the page digest chain the loader checks.
    const size_t security = (data + 15) & ~size_t(15);
    const size_t descriptors = security + 0x184;
    h.resize(std::max(h.size(), descriptors + pages.size() * 24 + 16), 0);
    PutBE32(h, 0, 0x58455832);  // XEX2
    PutBE32(h, 4, module_flags);
    PutBE32(h, 0x10, uint32_t(security));
    PutBE32(h, 0x14, uint32_t(count));
    PutBE32(h, security + 4,
            image_size ? image_size : uint32_t(pages.size() * page_size));
    PutBE32(h, security + 0x10C, page_size == 0x1000 ? 0x10000000 : 0);
    PutBE32(h, security + 0x110, base);
    std::memcpy(h.data() + security + 0x150, aes_key, 16);
    PutBE32(h, security + 0x180, uint32_t(pages.size()));
    for (size_t i = 0; i < pages.size(); ++i) {
      PutBE32(h, descriptors + i * 24, (uint32_t(1) << 4) | pages[i]);
    }
    for (size_t i = pages.size(); i-- > 0;) {
      uint8_t digest[20];
      mbedtls_sha1_context context;
      mbedtls_sha1_init(&context);
      mbedtls_sha1_starts(&context);
      if ((i + 1) * size_t(page_size) <= image.size()) {
        mbedtls_sha1_update(&context, image.data() + i * page_size, page_size);
      }
      mbedtls_sha1_update(&context, h.data() + descriptors + i * 24, 24);
      mbedtls_sha1_finish(&context, digest);
      mbedtls_sha1_free(&context);
      std::memcpy(i ? h.data() + descriptors + (i - 1) * 24 + 4
                    : h.data() + security + 0x114,
                  digest, 20);
    }
    if (!header_tail.empty()) {
      h.resize(std::max(h.size(), kTailOffset + header_tail.size()), 0);
      std::memcpy(h.data() + kTailOffset, header_tail.data(),
                  header_tail.size());
    }
    const size_t header_size = (h.size() + 0xFFF) & ~size_t(0xFFF);
    h.resize(header_size, 0);
    PutBE32(h, 8, uint32_t(header_size));
    return h;
  }

  std::vector<uint8_t> Build() const {
    std::vector<uint8_t> xex = Headers();
    xex.insert(xex.end(), image.begin(), image.end());
    return xex;
  }

  // Where the page digests are in the headers: section_digest up to the last
  // page descriptor.
  static size_t DigestsOffset(const std::vector<uint8_t>& headers) {
    return xe::load_and_swap<uint32_t>(headers.data() + 0x10) + 0x114;
  }
  size_t DigestsSize() const { return 0x70 + pages.size() * 24; }
};

// A delta title update (an .xexp) for a base built by XexFixture, with copy
// and zero records only.
struct XexpFixture {
  struct Record {
    uint32_t old_address;  // copied from, for a copy
    uint32_t new_address;
    uint16_t length;
    bool copy;  // else zeroes
  };
  std::vector<uint8_t> base_headers;
  uint32_t source_version = 0x00000001;
  uint32_t target_version = 0x00000A01;
  // Made for this base (its signature digest), or only for its key.
  bool signature_fit = true;
  bool key_fit = true;
  std::vector<Record> header_records;
  uint32_t image_source_offset = 0;
  uint32_t image_source_size = 0;
  uint32_t image_target_offset = 0;
  std::vector<Record> image_records;

  static void PutRecords(std::vector<uint8_t>& out,
                         const std::vector<Record>& records) {
    for (const Record& r : records) {
      const size_t at = out.size();
      out.resize(at + 12, 0);
      PutBE32(out, at, r.copy ? r.old_address : 0);
      PutBE32(out, at + 4, r.new_address);
      out[at + 8] = uint8_t(r.length >> 8);
      out[at + 9] = uint8_t(r.length);
      out[at + 11] = r.copy ? 1 : 0;
    }
    out.resize(out.size() + 12, 0);  // the end
  }

  std::vector<uint8_t> Data() const {
    std::vector<uint8_t> block(24, 0);  // the next block: none
    PutRecords(block, image_records);
    return block;
  }

  std::vector<uint8_t> Build() const {
    std::vector<uint8_t> h(0x1000, 0);
    PutBE32(h, 0, 0x58455832);  // XEX2
    PutBE32(h, 4, XEX_MODULE_TITLE | XEX_MODULE_PATCH_DELTA);
    PutBE32(h, 8, 0x1000);
    PutBE32(h, 0x10, 0x400);
    PutBE32(h, 0x14, 2);
    const std::vector<uint8_t> data = Data();
    // File format: not encrypted, one block of delta records.
    PutBE32(h, 0x18, XEX_HEADER_FILE_FORMAT_INFO);
    PutBE32(h, 0x1C, 0x100);
    PutBE32(h, 0x100, 8 + 4 + 24);
    h[0x104 + 1] = XEX_ENCRYPTION_NONE;
    h[0x106 + 1] = XEX_COMPRESSION_DELTA;
    PutBE32(h, 0x108, 0x8000);  // window size
    PutBE32(h, 0x10C, uint32_t(data.size()));
    mbedtls_sha1(data.data(), data.size(), h.data() + 0x110);
    // The delta descriptor.
    std::vector<uint8_t> header_delta;
    PutRecords(header_delta, header_records);
    const size_t d = 0x200;
    PutBE32(h, 0x20, XEX_HEADER_DELTA_PATCH_DESCRIPTOR);
    PutBE32(h, 0x24, uint32_t(d));
    PutBE32(h, d, uint32_t(header_delta.size()));
    PutBE32(h, d + 4, target_version);
    PutBE32(h, d + 8, source_version);
    const size_t base_security =
        xe::load_and_swap<uint32_t>(base_headers.data() + 0x10);
    mbedtls_sha1(base_headers.data() + base_security + 8, 0x100,
                 h.data() + d + 0xC);
    if (!signature_fit) {
      h[d + 0xC] ^= 0xFF;
    }
    // The image key the base's, under the patched headers' key: these
    // records don't change the key.
    uint8_t key[16];
    {
      mbedtls_aes_context aes;
      mbedtls_aes_init(&aes);
      static constexpr uint8_t kRetail[16] = {
          0x20, 0xB1, 0x85, 0xA5, 0x9D, 0x28, 0xFD, 0xC3,
          0x40, 0x58, 0x3F, 0xBB, 0x08, 0x96, 0xBF, 0x91};
      mbedtls_aes_setkey_dec(&aes, kRetail, 128);
      mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT,
                            base_headers.data() + base_security + 0x150, key);
      mbedtls_aes_setkey_enc(&aes, key, 128);
      mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, key,
                            h.data() + d + 0x20);
      mbedtls_aes_free(&aes);
    }
    if (!key_fit) {
      h[d + 0x20] ^= 0xFF;
    }
    PutBE32(h, d + 0x30, uint32_t(base_headers.size()));
    PutBE32(h, d + 0x40, image_source_offset);
    PutBE32(h, d + 0x44, image_source_size);
    PutBE32(h, d + 0x48, image_target_offset);
    std::memcpy(h.data() + d + 0x4C, header_delta.data(), header_delta.size());
    // Security info: its key, unused when not encrypted.
    PutBE32(h, 0x400 + 0x180, 0);
    h.insert(h.end(), data.begin(), data.end());
    return h;
  }
};

}  // namespace testing
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_TESTING_XEX_FIXTURE_H_
