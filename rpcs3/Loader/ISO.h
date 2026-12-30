#pragma once

#include "PSF.h"

#include "Utilities/File.h"
#include "util/types.hpp"
#include "Crypto/aes.h"

#include <optional>
#include <span>

bool is_iso_file(const std::string& path, u64* size = nullptr, bool* is_raw_device = nullptr);

void load_iso(const std::string& path);
void unload_iso();

// Why the image currently loaded cannot be read back. Either failure turns every read into garbage, so both are
// worth reporting to the user on their own instead of letting the boot fail later on for an unrelated reason
enum class iso_key_status
{
	OK,      // Either the image needs no key at all, or the one it is read back with does decrypt it
	MISSING, // The image is encrypted and no key was found for it
	INVALID  // A key file was found for the image, but it does not decrypt it: it belongs to another disc
};

iso_key_status get_iso_key_status();

constexpr u64 ISO_SECTOR_SIZE = 2048;

// The first 16 sectors are the system area (boot data): the volume descriptors always start right after it (ECMA-119)
constexpr u64 ISO_DESCRIPTORS_OFFSET = ISO_SECTOR_SIZE * 16;

/*
- Hijacked the "iso_archive::iso_archive" method to test if the ".iso" file is encrypted and sets a flag.
  The flag is set according to the first matching encryption type found following the order below:
  - Redump: ".dkey" or ".key" (as alternative) file, with the same name of the ".iso" file,
            exists in the same folder of the ".iso" file
  - 3k3y:   3k3y watermark exists at offset 0xF70
  If the flag is set then the "iso_file::read" method will decrypt the data on the fly

- Supported ISO encryption type:
  - Decrypted (.iso)
  - 3k3y (decrypted / encrypted) (.iso)
  - Redump (encrypted) (.iso + .dkey / .key)

- Unsupported ISO encryption type:
  - Encrypted split ISO files
*/

// Struct to store ISO region information (storing addresses instead of LBA since we need to compare
// the address anyway, so would have to multiply or divide every read if storing LBA)
struct iso_region_info
{
	bool encrypted = false;
	u64 region_first_addr = 0;
	u64 region_last_addr = 0;
};

// Enum to decide ISO encryption type
enum class iso_encryption_type
{
	NONE,
	DEC_3K3Y,
	ENC_3K3Y,
	REDUMP
};

// Enum returned by checking type
enum class iso_type_status
{
	NOT_ISO,
	REDUMP_ISO,
	ERROR_OPENING_KEY,
	ERROR_PROCESSING_KEY
};

class iso_archive;
struct iso_fs_node;

// A disc stored in something else than a plain image or a drive, e.g. a compressed archive. It holds either an image,
// read back through "iso_file" like any other image, or the files of a disc folder layout, which it serves directly
class iso_container
{
public:
	virtual ~iso_container() = default;

	// Whether an image is held, instead of the files of a disc folder layout
	virtual bool is_image() const = 0;

	// The held image
	virtual fs::file open_image() const = 0;

	// The decryption key stored along with the held image, if any
	virtual fs::file open_key() const = 0;

	// Builds the hierarchy of the held disc folder layout
	virtual bool form_hierarchy(iso_fs_node& root) const = 0;

	// Opens a file of the held disc folder layout, out of one of the nodes built by "form_hierarchy()"
	virtual fs::file open_file(const iso_fs_node& node) const = 0;
};

// Tells whether the path points to a container, out of its name and a quick look at its header only
bool is_iso_container(const std::string& path);

// Opens the container the path points to, or returns nothing when it is not one
std::shared_ptr<iso_container> open_iso_container(const std::string& path);

// ISO file decryption class
class iso_file_decryption
{
private:
	aes_context m_aes_dec;
	iso_encryption_type m_enc_type = iso_encryption_type::NONE;
	std::vector<iso_region_info> m_region_info;

	// Left unset until asked, since the key search only answers it for free on the paths that read a block off the
	// image anyway. Nothing but a failing boot ever asks, so a game list scan never pays for the answer
	std::optional<iso_key_status> m_key_status;

	static iso_type_status get_key(const std::string& key_path, aes_context* aes_ctx = nullptr);
	static iso_type_status get_key(const fs::file& key_file, std::string_view key_name, aes_context* aes_ctx = nullptr);

	// "content_encrypted" comes back set when the content turned out to still be encrypted, which the blocks read to
	// test the keys tell on their own: it spares the caller reading them a second time
	static iso_type_status retrieve_key(iso_archive& archive, std::string& key_path, aes_context& aes_ctx, bool& content_encrypted);

	// Tests the key file that was picked up by the name of the image, which nothing has verified yet, and drops it
	// when the content turns out to need no key at all
	void verify_key_file(iso_archive& archive);

public:
	// Searches for a key file carrying the name of the image, next to it and in the redump keys folder
	static iso_type_status find_key(const std::string& path, std::string* key_path = nullptr, aes_context* aes_ctx = nullptr);
	static iso_type_status check_type(const std::string& path, std::string* key_path = nullptr, aes_context* aes_ctx = nullptr);

	bool init(const std::string& path, iso_archive* archive = nullptr);

	// Sets the decryption key out of the "D1" of the disc, for an encrypted image no key file was found for
	// (an IRD file stores that very field, so a game checked against one can be read back without a ".dkey").
	// The key is put through the very same test a key file goes through, so one belonging to another disc is
	// refused instead of turning every read into garbage
	bool set_key_from_d1(iso_archive& archive, const std::array<u8, 16>& disc_key);

	iso_encryption_type get_enc_type() const { return m_enc_type; }

	// Tells whether the content of the image can be read back at all, and if not what is wrong with its key.
	// Resolving the answer may read a block, so this is not for a caller that only wants the metadata of the image
	iso_key_status get_key_status(iso_archive& archive);

	bool decrypt(u64 offset, const std::span<u8> buffer, const std::string& name);
};

struct iso_extent_info
{
	u64 start = 0;
	u64 size = 0;
};

struct iso_fs_metadata
{
	std::string name;
	s64 time = 0;
	bool is_directory = false;
	bool has_multiple_extents = false;
	u32 container_node = umax; // Identifies the node to the container serving it (disc folder layout only)
	std::vector<iso_extent_info> extents;

	u64 size() const;
};

struct iso_fs_node
{
	iso_fs_metadata metadata {};
	std::vector<std::unique_ptr<iso_fs_node>> children;
};

class iso_file : public fs::file_base
{
protected:
	// Shared backing is accessed only through positional reads. Member cursors are local.
	std::shared_ptr<fs::file> m_file;
	iso_fs_metadata m_meta;
	bool m_raw_device = false;
	u64 m_pos = 0;

	std::pair<u64, iso_extent_info> get_extent_pos(u64 pos) const;
	u64 local_extent_remaining(u64 pos) const;
	u64 local_extent_size(u64 pos) const;
	u64 file_offset(u64 pos) const;

public:
	iso_file(const std::string& path, bs_t<fs::open_mode> mode = fs::read);
	iso_file(const std::string& path, bs_t<fs::open_mode> mode, const iso_fs_node& node);
	iso_file(std::shared_ptr<fs::file> source, bool raw_device, const iso_fs_metadata& metadata);

	// Points the object at another node of the same image, keeping the handle it already holds open: a caller
	// walking many files of an image pays for a single open instead of one per file, which on a disc held by a
	// drive is what the whole walk costs
	void rebind(const iso_fs_node& node);

	explicit operator bool() const { return m_file && *m_file; }

	fs::stat_t get_stat() override;
	bool trunc(u64 length) override;
	u64 read(void* buffer, u64 size) override;
	u64 read_at(u64 offset, void* buffer, u64 size) override;
	u64 write(const void* buffer, u64 size) override;
	u64 seek(s64 offset, fs::seek_mode whence) override;
	u64 size() override;

	void release() override;

	friend class iso_file_decryption;
};

class iso_file_encrypted : public iso_file
{
private:
	std::shared_ptr<iso_file_decryption> m_dec;

public:
	iso_file_encrypted(const std::string& path, bs_t<fs::open_mode> mode, const iso_fs_node& node, std::shared_ptr<iso_file_decryption> dec);
	iso_file_encrypted(std::shared_ptr<fs::file> source, bool raw_device, const iso_fs_metadata& metadata, std::shared_ptr<iso_file_decryption> dec);

	u64 read_at(u64 offset, void* buffer, u64 size) override;
};

class iso_dir : public fs::dir_base
{
private:
	const iso_fs_node& m_node;
	u64 m_pos = 0;

public:
	iso_dir(const iso_fs_node& node)
		: m_node(node)
	{}

	bool read(fs::dir_entry&) override;
	void rewind() override;
};

// Represents the .iso file itself
class iso_archive
{
private:
	void invalidate();

	std::string m_path;
	std::shared_ptr<iso_container> m_container;
	std::shared_ptr<fs::file> m_source;
	bool m_raw_device = false;
	iso_fs_node m_root {};
	std::shared_ptr<iso_file_decryption> m_dec;

public:
	// Parses the volume descriptor set and the directory records of an ISO9660 file system out of an already
	// opened stream, filling in the hierarchy rooted at "root" ("path" is only used for logging).
	// It works on any stream holding the ECMA-119 structures at the sector positions they lie at on the disc,
	// so it serves both a whole ISO image and the ISO header an IRD file stores
	static bool iso_parse_file_system(fs::file& file, iso_fs_node& root, const std::string& path);

	iso_archive(const std::string& path);

	// Hands the decryption the "D1" of the disc, so that an encrypted image whose key file is missing can still
	// be read back. Only worth calling when the image turned out to be unreadable as it is
	bool set_disc_key(const std::array<u8, 16>& disc_key);

	const std::string& path() const { return m_path; }
	const iso_fs_node& root() const { return m_root; }
	const std::shared_ptr<iso_container>& container() const { return m_container; }
	iso_encryption_type get_enc_type() const { return m_dec ? m_dec->get_enc_type() : iso_encryption_type::NONE; }
	iso_key_status get_key_status() { return m_dec ? m_dec->get_key_status(*this) : iso_key_status::OK; }

	iso_fs_node* retrieve(const std::string& path);
	bool is_valid() const;
	bool exists(const std::string& path);
	bool is_file(const std::string& path);

	std::unique_ptr<fs::file_base> get_iso_file(const std::string& path, bs_t<fs::open_mode> mode, const iso_fs_node& node);
	std::unique_ptr<fs::file_base> open(const std::string& path);
	psf::registry open_psf(const std::string& path);

	friend class iso_file;
	friend class iso_file_decryption;
};

class iso_device : public fs::device_base
{
private:
	std::string m_path;
	iso_archive m_archive;

public:
	inline static std::string virtual_device_name = "/vfsv0_virtual_iso_overlay_fs_dev";

	iso_device(const std::string& iso_path, const std::string& device_name = virtual_device_name)
		: m_path(iso_path), m_archive(iso_path)
	{
		fs_prefix = device_name;
	}

	~iso_device() override = default;

	const std::string& get_loaded_iso() const { return m_path; }
	iso_key_status get_key_status() { return m_archive.get_key_status(); }

	bool stat(const std::string& path, fs::stat_t& info) override;
	bool statfs(const std::string& path, fs::device_stat& info) override;

	std::unique_ptr<fs::file_base> open(const std::string& path, bs_t<fs::open_mode> mode) override;
	std::unique_ptr<fs::dir_base> open_dir(const std::string& path) override;
};
