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
};

}  // namespace testing
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_TESTING_XEX_FIXTURE_H_
