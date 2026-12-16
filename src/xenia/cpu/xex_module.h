/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_XEX_MODULE_H_
#define XENIA_CPU_XEX_MODULE_H_

#include <atomic>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "xenia/base/mapped_memory.h"
#include "xenia/cpu/module.h"
#include "xenia/kernel/util/xex2_info.h"

namespace xe {
namespace kernel {
class KernelState;
}  // namespace kernel
}  // namespace xe

namespace xe {
namespace cpu {

constexpr fourcc_t kXEX0Signature = make_fourcc("XEX0");
constexpr fourcc_t kXEXQSignature = make_fourcc("XEX?");
constexpr fourcc_t kXEXHSignature = make_fourcc("XEX-");
constexpr fourcc_t kXEX25Signature = make_fourcc("XEX%");
constexpr fourcc_t kXEX1Signature = make_fourcc("XEX1");
constexpr fourcc_t kXEX2Signature = make_fourcc("XEX2");
constexpr fourcc_t kElfSignature = make_fourcc(0x7F, 'E', 'L', 'F');
constexpr fourcc_t kXBESignature = make_fourcc("XBEH");

class Runtime;
struct XexHostImage;
struct InfoCacheFlags {
  uint32_t was_resolved : 1;  // has this address ever been called/requested
                              // via resolvefunction?
  uint32_t accessed_mmio : 1;
  uint32_t is_syscall_func : 1;
  uint32_t is_return_site : 1;  // address can be reached from another function
                                // by returning
  uint32_t reserved : 28;
};
static_assert(sizeof(InfoCacheFlags) == 4,
              "InfoCacheFlags size should be equal to sizeof ppc instruction.");

// The flags share one 32-bit word in a shared mmap and are written by several
// threads. Set bits atomically so concurrent writes don't lose updates.
inline void AtomicSetInfoCacheFlags(InfoCacheFlags* slot, InfoCacheFlags bits) {
  uint32_t mask;
  std::memcpy(&mask, &bits, sizeof(mask));
  std::atomic_ref<uint32_t>(*reinterpret_cast<uint32_t*>(slot))
      .fetch_or(mask, std::memory_order_relaxed);
}

struct XexInfoCache {
  // increment this to invalidate all user infocaches
  static constexpr uint32_t CURRENT_INFOCACHE_VERSION = 4;

  struct InfoCacheFlagsHeader {
    uint32_t version;

    unsigned char reserved[252];

    InfoCacheFlags* LookupFlags(unsigned offset) {
      return &reinterpret_cast<InfoCacheFlags*>(&this[1])[offset];
    }
  };
  /*
        for every 4-byte aligned address, records a 4 byte set of flags.
  */
  std::unique_ptr<MappedMemory> executable_addr_flags_;

  void Init(class XexModule*);
  InfoCacheFlagsHeader* GetHeader() {
    if (!executable_addr_flags_) {
      return nullptr;
    }
    uint8_t* data = executable_addr_flags_->data();

    if (!data) {
      return nullptr;
    }
    return reinterpret_cast<InfoCacheFlagsHeader*>(data);
  }

  InfoCacheFlags* LookupFlags(unsigned offset) {
    offset /= 4;
    if (!executable_addr_flags_) {
      return nullptr;
    }
    uint8_t* data = executable_addr_flags_->data();

    if (!data) {
      return nullptr;
    }
    return reinterpret_cast<InfoCacheFlagsHeader*>(data)->LookupFlags(offset);
  }
};

class XexModule : public xe::cpu::Module {
 public:
  struct ImportLibraryFn {
   public:
    uint32_t ordinal;
    uint32_t value_address;
    uint32_t thunk_address;
  };
  struct ImportLibrary {
   public:
    std::string name;
    uint32_t id;
    xe_xex2_version_t version;
    xe_xex2_version_t min_version;
    std::vector<ImportLibraryFn> imports;
  };
  struct SecurityInfoContext {
    const char* rsa_signature;
    const char* aes_key;
    uint32_t image_size;
    uint32_t image_flags;
    uint32_t export_table;
    uint32_t load_address;
    uint32_t page_descriptor_count;
    const xex2_page_descriptor* page_descriptors;
  };
  enum XexFormat {
    kFormatUnknown,
    kFormatXex0,
    kFormatXexQ,   // ?
    kFormatXexH,   // -
    kFormatXex25,  // %
    kFormatXex1,
    kFormatXex2,
  };

  XexModule(Processor* processor, kernel::KernelState* kernel_state);
  virtual ~XexModule();

  bool loaded() const { return loaded_; }
  const xex2_header* xex_header() const {
    return reinterpret_cast<const xex2_header*>(xex_header_mem_.data());
  }
  const SecurityInfoContext* xex_security_info() const {
    return &security_info_;
  }

  uint32_t image_size() const {
    assert_not_zero(base_address_);

    // Calculate the new total size of the XEX image from its headers.
    auto heap = memory()->LookupHeap(base_address_);
    uint32_t total_size = 0;
    for (uint32_t i = 0; i < xex_security_info()->page_descriptor_count; i++) {
      // Byteswap the bitfield manually.
      xex2_page_descriptor desc;
      desc.value =
          xe::byte_swap(xex_security_info()->page_descriptors[i].value);

      total_size += desc.page_count * heap->page_size();
    }
    return total_size;
  }

  const std::vector<ImportLibrary>* import_libraries() const {
    return &import_libs_;
  }
  // The modules it imports from that failed to load, whose imports are left
  // unresolved.
  const std::vector<std::string>& missing_import_libraries() const {
    return missing_import_libs_;
  }

  const xex2_opt_execution_info* opt_execution_info() const {
    xex2_opt_execution_info* retval = nullptr;
    GetOptHeader(XEX_HEADER_EXECUTION_INFO, &retval);
    return retval;
  }

  const xex2_opt_file_format_info* opt_file_format_info() const {
    xex2_opt_file_format_info* retval = nullptr;
    GetOptHeader(XEX_HEADER_FILE_FORMAT_INFO, &retval);
    return retval;
  }

  std::vector<uint32_t> opt_alternate_title_ids() const {
    return opt_alternate_title_ids_;
  }

  const uint32_t base_address() const { return base_address_; }
  const bool is_dev_kit() const { return is_dev_kit_; }

  // The function entries the kernel's unwinder searches: the image's
  // exception directory, else its .pdata section without the zero padding.
  uint32_t function_entries() const { return function_entries_; }
  uint32_t function_entry_count() const { return function_entry_count_; }

  // Section type of the image page containing `address`.
  bool GetPageSectionType(uint32_t address, xex2_section_type* out_type) const;

  // Gets an optional header. Returns NULL if not found.
  // Special case: if key & 0xFF == 0x00, this function will return the value,
  // not a pointer! This assumes out_ptr points to uint32_t.
  static bool GetOptHeader(const xex2_header* header, xex2_header_keys key,
                           void** out_ptr);
  bool GetOptHeader(xex2_header_keys key, void** out_ptr) const;

  // Ultra-cool templated version
  // Special case: if key & 0xFF == 0x00, this function will return the value,
  // not a pointer! This assumes out_ptr points to uint32_t.
  template <typename T>
  static bool GetOptHeader(const xex2_header* header, xex2_header_keys key,
                           T* out_ptr) {
    return GetOptHeader(header, key, reinterpret_cast<void**>(out_ptr));
  }

  template <typename T>
  bool GetOptHeader(xex2_header_keys key, T* out_ptr) const {
    return GetOptHeader(key, reinterpret_cast<void**>(out_ptr));
  }

  static const void* GetSecurityInfo(const xex2_header* header);

  const PESection* GetPESection(const char* name);

  uint32_t GetProcAddress(uint16_t ordinal) const;
  uint32_t GetProcAddress(const std::string_view name) const;

  int ApplyPatch(XexModule* module);
  // Applies a delta title update (an .xexp) to an executable read on the host,
  // as ApplyPatch applies it to a loaded one: |image|'s headers, data and base
  // become the updated executable's. In place, with no second copy of the
  // image: on an error (ApplyPatch's code) its data can be part patched, so
  // the image is to be dropped.
  static int ApplyPatchToHostImage(XexHostImage& image,
                                   std::span<const uint8_t> xexp);
  // Whether |image| matches the page digest chain of |security|, with pages
  // of |page_size|: whether it is the image the headers describe.
  static bool PageDigestsMatch(const xex2_security_info& security,
                               std::span<const uint8_t> image,
                               uint32_t page_size);
  // Whether this patch's image key fits |module|, the check ApplyPatch makes
  // once the headers are patched. A region's own headers change the base's
  // signature but not its key so this also passes for the same build released
  // elsewhere.
  bool PatchImageKeyMatches(const XexModule& module) const;
  // The same check on headers read from files, |dev_kit| naming the key the
  // base is encrypted with.
  static bool PatchKeyFits(std::span<const uint8_t> base_headers,
                           std::span<const uint8_t> patch_headers,
                           bool dev_kit);
  // The headers as loaded, header_size bytes.
  std::span<const uint8_t> header_data() const { return xex_header_mem_; }
  bool Load(const std::string_view name, const std::string_view path,
            const void* xex_addr, size_t xex_length);
  // Whether the loaded image matches its page digests, as the console checks
  // on load. A modified executable doesn't, and still runs.
  bool image_digests_match() const { return image_digests_match_; }
  // Decodes the image again from another read of the same file, with the key
  // Load found. False if it can't be decoded.
  bool RereadImage(const void* xex_addr, size_t xex_length);
  bool LoadContinue();
  bool Unload();

  bool ContainsAddress(uint32_t address) override;

  const std::string& name() const override { return name_; }
  bool is_executable() const override {
    return (xex_header()->module_flags & XEX_MODULE_TITLE) != 0;
  }

  bool is_valid_executable() const;
  // A module of resources alone has no code, nor a PE image.
  bool has_code() const;

  bool is_patch() const {
    assert_not_null(xex_header());
    if (!xex_header()) {
      return false;
    }
    return (xex_header()->module_flags &
            (XEX_MODULE_MODULE_PATCH | XEX_MODULE_PATCH_DELTA |
             XEX_MODULE_PATCH_FULL));
  }

  InfoCacheFlags* GetInstructionAddressFlags(uint32_t guest_addr) override;

  virtual void Precompile() override;
  // Compiles everything early precompilation discovers, if enabled.
  void PrecompileDiscoveredFunctions();
  // Compiles the CRT static initializers and their callees. Call after all
  // code patching and before the entry point runs.
  void PrecompileStaticInitializers();

 protected:
  std::unique_ptr<Function> CreateFunction(uint32_t address) override;

 private:
  void PrecompileKnownFunctions();
  std::vector<uint32_t> FindStaticInitializers() const;
  bool IsCodeAddress(uint32_t address) const {
    return !(address & 3) && address >= low_address_ && address < high_address_;
  }
  std::vector<uint32_t> PreanalyzeCode();
  friend struct XexInfoCache;
  void ReadSecurityInfo();
  // Applies a patch's header delta to |headers|, the base's own or a copy.
  // Returns 0 or ApplyPatch's error code.
  static int PatchHeaders(const xex2_opt_delta_patch_descriptor& descriptor,
                          uint32_t window_size, std::vector<uint8_t>& headers);
  // Whether the image matches the page digest chain. section_digest hashes
  // the first page region with its descriptor and each data_digest hashes the
  // next region with its descriptor.
  bool PageDigestsMatch() const;
  // The image half of ApplyPatch, on |image|: the original image, room for the
  // patched one. Returns 0 or ApplyPatch's error code.
  static int ApplyImageDelta(const xex2_opt_delta_patch_descriptor& descriptor,
                             const xex2_opt_file_format_info& format,
                             const uint8_t* session_key,
                             std::span<const uint8_t> patch_data,
                             std::span<uint8_t> image, uint32_t new_image_size);

  int ReadImage(const void* xex_addr, size_t xex_length, const uint8_t* key);
  bool AllocImage(uint32_t size);
  void ReleaseImage();
  int ReadImageUncompressed(const void* xex_addr, size_t xex_length);
  int ReadImageBasicCompressed(const void* xex_addr, size_t xex_length);
  int ReadImageCompressed(const void* xex_addr, size_t xex_length);

  int ReadPEHeaders();

  bool SetupLibraryImports(const std::string_view name,
                           const xex2_import_library* library);
  bool FindSaveRest();

  kernel::KernelState* kernel_state_ = nullptr;
  std::string name_;
  std::string path_;
  std::vector<uint8_t> xex_header_mem_;  // Holds the xex header
  std::vector<uint8_t> xexp_data_mem_;   // Holds XEXP patch data

  std::vector<ImportLibrary>
      import_libs_;  // pre-loaded import libraries for ease of use
  std::vector<std::string> missing_import_libs_;
  std::vector<PESection> pe_sections_;

  // XEX_HEADER_ALTERNATE_TITLE_IDS loaded into a safe std::vector
  std::vector<uint32_t> opt_alternate_title_ids_;

  uint8_t session_key_[0x10];
  bool is_dev_kit_ = false;
  const uint8_t* image_key_ = nullptr;
  bool image_digests_match_ = true;
  bool image_allocated_ = false;  // Image memory at base_address_ is ours?

  bool loaded_ = false;         // Loaded into memory?
  bool finished_load_ = false;  // PE/imports/symbols/etc all loaded?

  uint32_t base_address_ = 0;
  uint32_t low_address_ = 0;
  uint32_t high_address_ = 0;
  uint32_t function_entries_ = 0;
  uint32_t function_entry_count_ = 0;

  XexFormat xex_format_ = kFormatUnknown;
  SecurityInfoContext security_info_ = {};

  uint8_t image_sha_bytes_[20];
  std::string image_sha_str_;
  XexInfoCache info_cache_;
};

// Decrypts a retail XEX2 image key, which only the hypervisor can on a console.
void DecryptXex2ImageKey(const uint8_t* encrypted_key, uint8_t* key);

// An XEX2's image read into host memory, decrypted and decompressed, for
// reading a module's resources without loading it (the iOS app takes the
// built-in gamer pictures from the installed xam this way).
struct XexHostImage {
  uint32_t base_address = 0;
  // Decrypted with the devkit key.
  bool dev_kit = false;
  std::vector<uint8_t> data;
  std::vector<xex2_resource> resources;
  // The executable's headers, header_size bytes.
  std::vector<uint8_t> headers;

  // A resource's bytes by name, or empty if there's none in the image.
  std::span<const uint8_t> Resource(std::string_view name) const;
};
// An optional header's data in an executable's |headers|, checked to hold
// |size| bytes; for keys whose low byte is 0 or 1, the value in the entry.
// Null if there's none or the headers are broken; |listed|, if given, tells
// them apart: false only when the headers are readable and don't list |key|.
const uint8_t* FindXexOptHeader(std::span<const uint8_t> headers,
                                xex2_header_keys key, size_t size,
                                bool* listed = nullptr);
// The security info in an executable's |headers|, with all of its page
// descriptors in them. Null if the headers are broken.
const xex2_security_info* FindXexSecurityInfo(std::span<const uint8_t> headers);

// The executable heap a module based at |base_address| loads in, as Memory
// lays them out: 64 KB pages from 0x80000000, 4 KB pages from 0x90000000,
// 256 MB each. Nothing for a base outside them.
struct XexImageHeap {
  uint32_t end = 0;
  uint32_t page_size = 0;
};
std::optional<XexImageHeap> GetXexImageHeap(uint32_t base_address);
// Whether an image of |image_size| bytes based at |base_address| fits its
// executable heap.
bool XexImageFitsHeap(uint32_t base_address, uint32_t image_size);

// Retail or devkit keys; none, basic or normal (LZX) compression. Nothing if
// the file isn't such an XEX2 or doesn't decrypt.
std::optional<XexHostImage> ReadXexHostImage(std::span<const uint8_t> xex);

// How a title update's patch fits a base executable: made for it (its source
// digest is the base's signature's), made for the same code under another
// release's headers (its image key fits, which ApplyPatch's page digest check
// then confirms), or not at all. |dev_kit| names the base's key.
enum class TitleUpdateFit { kNone, kKey, kSignature };
// Whether the patch was made for the base: its source digest is the digest of
// the base's signature.
bool TitleUpdateSignatureFits(std::span<const uint8_t> base_headers,
                              std::span<const uint8_t> patch_headers);
TitleUpdateFit GetTitleUpdateFit(std::span<const uint8_t> base_headers,
                                 std::span<const uint8_t> patch_headers,
                                 bool dev_kit);
// The version a patch updates to, 0 if its headers don't say.
uint32_t GetPatchTargetVersion(std::span<const uint8_t> patch_headers);
struct TitleUpdateCandidate {
  TitleUpdateFit fit = TitleUpdateFit::kNone;
  uint32_t target_version = 0;
};
// Which of the installed updates, in the order they're listed, launch applies:
// the best fit, then the newest, then the first listed. Nothing if none fits.
std::optional<size_t> PickTitleUpdate(
    std::span<const TitleUpdateCandidate> candidates);

// What UserModule's hash covers of a loaded module, from its base: from its
// first code page descriptor to its last, each descriptor counted as one page
// of |page_size|, the page size of the heap it is loaded in. Patch files name
// builds by this hash, so it stays as it is. Nothing if there's no code.
struct ModuleCodeRange {
  uint32_t offset = 0;
  uint32_t size = 0;
};
std::optional<ModuleCodeRange> GetModuleCodeRange(
    std::span<const xex2_page_descriptor> page_descriptors, uint32_t page_size);
uint64_t HashModuleCode(std::span<const uint8_t> code);

// The thunk the loader puts in place of an import no loaded module exports:
// sc 2; blr; nop; nop.
void WriteImportSyscallThunk(uint8_t* thunk);

// Rewrites |image|'s import thunks in its code as the loader does, so that its
// code reads as it does once loaded, and gives UserModule's hash of it.
// Nothing, and |image| unchanged, when that can't be known without loading:
// the headers don't describe the image, or an import whose value depends on
// what else is loaded is in the hashed range.
std::optional<uint64_t> LoadXexHostImageCode(XexHostImage& image);

}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_XEX_MODULE_H_
