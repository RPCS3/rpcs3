#include "stdafx.h"

#include "ISO.h"
#include "CHD.h"
#include "Emu/VFS.h"
#include "Emu/system_utils.hpp"
#include "Emu/System.h"
#include "Crypto/utils.h"

#include <chrono>
#include <codecvt>
#include <algorithm>
#include <cmath>
#include <stack>
#include <span>
#include <cstdlib>

LOG_CHANNEL(sys_log, "SYS");
LOG_CHANNEL(iso_log, "ISO");

struct iso_sector
{
	u64 lba_address = 0;
	u64 offset = 0;
	u64 size = 0;
	u64 address_aligned = 0;
	u64 offset_aligned = 0;
	u64 size_aligned = 0;
};

// How much of a raw device is read per request: one ISO_SECTOR_SIZE at a time costs a command, and often a seek, per sector
constexpr u64 ISO_RAW_READ_SIZE = ISO_SECTOR_SIZE * 512; // 1 MB

static void* get_aligned_buf()
{
	static thread_local struct aligned_buf
	{
		void* buf;

		aligned_buf() noexcept
		{
			// IMPORTANT NOTE: it must be aligned on the sector size of the volume to support a raw device, otherwise any read from
			// file will fail (an optical medium always uses ISO_SECTOR_SIZE, so aligning it on a sector is enough)
#if defined(_WIN32)
			buf = _aligned_malloc(ISO_RAW_READ_SIZE, ISO_SECTOR_SIZE);
#else
			buf = std::aligned_alloc(ISO_SECTOR_SIZE, ISO_RAW_READ_SIZE);
#endif
		}

		~aligned_buf() noexcept
		{
#if defined(_WIN32)
			_aligned_free(buf);
#else
			std::free(buf);
#endif
		}
	} s_aligned_buf {};

	return ensure(s_aligned_buf.buf);
}

static std::shared_ptr<fs::file> open_iso_source(const std::string& path, bool raw_device, bool* is_chd = nullptr)
{
	fs::file file(path);
	if (is_chd)
	{
		*is_chd = false;
	}
	if (file && !raw_device)
	{
		if (is_chd_image(file))
		{
			if (is_chd)
			{
				*is_chd = true;
			}
			file = fs::file(open_chd_image(std::move(file), path));
		}
	}
	return std::make_shared<fs::file>(std::move(file));
}

static bool is_iso_file(iso_file& file, u64* size = nullptr)
{
	// The standard identifier ("CD001") follows the type of the first volume descriptor
	if (!file || file.size() < ISO_DESCRIPTORS_OFFSET + 6)
	{
		return false;
	}

	char magic[5];

	if (file.read_at(ISO_DESCRIPTORS_OFFSET + 1, magic, 5) != 5)
	{
		return false;
	}

	const bool ret = magic[0] == 'C' && magic[1] == 'D' && magic[2] == '0' && magic[3] == '0' && magic[4] == '1';

	if (size && ret)
	{
		*size = file.size();
	}

	return ret;
}

bool is_iso_file(const std::string& path, u64* size, bool* is_raw_device)
{
	if (is_raw_device)
	{
		*is_raw_device = false;
	}

	if (path.empty())
	{
		return false;
	}

	// Recognizing a container fully means reading its whole index: what it holds is checked once it is opened
	if (is_iso_container(path))
	{
		if (size)
		{
			*size = fs::file(path).size();
		}

		return true;
	}

	std::string new_path = path;

	// "new_path" is updated with the raw device path in case "path" points to a BD drive
	const bool raw_device = fs::get_optical_raw_device(path, &new_path);

	if (!raw_device && !fs::is_file(path))
	{
		return false;
	}

	if (is_raw_device)
	{
		*is_raw_device = raw_device;
	}

	fs::file image(new_path);

	if (!raw_device && is_chd_image(image))
	{
		const u64 physical_size = image.size();

		if (!is_supported_chd_image(std::move(image), new_path))
		{
			return false;
		}

		if (size)
		{
			*size = physical_size;
		}

		return true;
	}

	auto source = std::make_shared<fs::file>(std::move(image));
	iso_file file(source, raw_device, { .name = new_path, .extents = {{0, *source ? source->size() : 0}} });

	return is_iso_file(file, size);
}

// Reset the iv to a particular LBA
static void reset_iv(std::array<u8, 16>& iv, u32 lba)
{
	memset(iv.data(), 0, 12);

	iv[12] = (lba & 0xFF000000) >> 24;
	iv[13] = (lba & 0x00FF0000) >> 16;
	iv[14] = (lba & 0x0000FF00) >> 8;
	iv[15] = (lba & 0x000000FF) >> 0;
}

// Main function that will decrypt the sector(s)
static bool decrypt_data(aes_context& aes, u64 offset, const std::span<u8> buffer, const std::span<u8> out_buffer, u64 size)
{
	// The following preliminary checks are good to be provided.
	// Commented out to gain a bit of performance, just because we know the caller is providing values in the expected range

	//if (size == 0)
	//{
	//	return false;
	//}

	//if ((size % 16) != 0)
	//{
	//	iso_log.error("decrypt_data: Requested ciphertext blocks' size must be a multiple of 16 (%llu)", size);
	//	return;
	//}

	u32 cur_sector_lba = static_cast<u32>(offset / ISO_SECTOR_SIZE); // First sector's LBA
	const u32 sector_count = static_cast<u32>((offset + size - 1) / ISO_SECTOR_SIZE) - cur_sector_lba + 1;
	const u64 sector_offset = offset % ISO_SECTOR_SIZE;

	std::array<u8, 16> iv;
	u64 cur_offset;

	// If the offset is not at the beginning of a sector, the first 16 bytes in the buffer
	// represents the IV for decrypting the next data in the buffer.
	// Otherwise, the IV is based on sector's LBA
	if (sector_offset != 0)
	{
		std::memcpy(iv.data(), buffer.data(), iv.size());
		cur_offset = iv.size();
	}
	else
	{
		reset_iv(iv, cur_sector_lba);
		cur_offset = 0;
	}

	u64 cur_size = sector_offset + size <= ISO_SECTOR_SIZE ? size : ISO_SECTOR_SIZE - sector_offset;
	cur_size -= cur_offset;

	// Partial (or even full) first sector
	if (aes_crypt_cbc(&aes, AES_DECRYPT, cur_size, iv.data(), &buffer[cur_offset], &out_buffer[cur_offset]) != 0)
	{
		iso_log.error("decrypt_data: Error decrypting data on first sector read");
		return false;
	}

	if (sector_count < 2) // If no more sector(s)
	{
		return true;
	}

	cur_offset += cur_size;

	const u32 inner_sector_count = sector_count > 2 ? sector_count - 2 : 0; // Remove first and last sector

	// Inner sector(s), if any
	for (u32 i = 0; i < inner_sector_count; i++)
	{
		reset_iv(iv, ++cur_sector_lba); // Next sector's IV

		if (aes_crypt_cbc(&aes, AES_DECRYPT, ISO_SECTOR_SIZE, iv.data(), &buffer[cur_offset], &out_buffer[cur_offset]) != 0)
		{
			iso_log.error("decrypt_data: Error decrypting data on inner sector(s) read");
			return false;
		}

		cur_offset += ISO_SECTOR_SIZE;
	}

	reset_iv(iv, ++cur_sector_lba); // Next sector's IV

	// Partial (or even full) last sector
	if (aes_crypt_cbc(&aes, AES_DECRYPT, size - cur_offset, iv.data(), &buffer[cur_offset], &out_buffer[cur_offset]) != 0)
	{
		iso_log.error("decrypt_data: Error decrypting data on last sector read");
		return false;
	}

	return true;
}

// Only the leading AES block of a file has to be read and decrypted to check its magic value: in CBC the first 16
// bytes of plaintext come out of the first 16 bytes of ciphertext and the IV alone, and every magic value is
// shorter than that. The IV is the one of the sector, never the block before it, since a file begins where an
// extent does, which is always a sector boundary
constexpr u64 ISO_MAGIC_BLOCK_SIZE = 16;

// The leading bytes of a well known file of the image, the ones its magic value lies in once properly decrypted
struct iso_magic_block
{
	std::string_view magic;                       // What those bytes must read as
	std::array<u8, ISO_MAGIC_BLOCK_SIZE> data {}; // The bytes as they lie on the disc
	u64 offset = 0;                               // Where they start, which the decryption IV is built out of
};

static iso_type_status read_magic_blocks(iso_archive& archive, const std::shared_ptr<fs::file>& source, bool raw_device, std::vector<iso_magic_block>& blocks)
{
	//
	// Read the leading bytes of every file of the archive present on the list of well known encrypted files: those are
	// the bytes a candidate key is tested against
	//

	// Built once: the paths are looked up as they are, so keeping them as strings spares an allocation on every call.
	// Every one the image holds is read, since an install disc has no EBOOT.BIN while a disc always carries a LIC.DAT
	static const std::array<std::pair<std::string, std::string_view>, 2> dec_magics {{
		{"PS3_GAME/LICDIR/LIC.DAT", "PS3LICDA"},
		{"PS3_GAME/USRDIR/EBOOT.BIN", "SCE"}
	}};

	// One handle serves every block: it is pointed at each of the files in turn, which costs nothing but the
	// metadata of the node, while building a file object per node would open the image again for each of them
	iso_file iso_file(source, raw_device, {});

	if (!iso_file)
	{
		return iso_type_status::NOT_ISO;
	}

	blocks.reserve(dec_magics.size());

	for (const auto& [file_path, magic] : dec_magics)
	{
		const iso_fs_node* node = archive.retrieve(file_path);

		if (!node || node->metadata.extents.empty())
		{
			continue;
		}

		// Only the leading block is ever decrypted to check a magic value, so none of them may outgrow it
		ensure(magic.size() <= ISO_MAGIC_BLOCK_SIZE);

		// Where the file begins in the image, which is what the decryption builds its IV out of
		iso_magic_block block {.magic = magic, .offset = node->metadata.extents.front().start * ISO_SECTOR_SIZE};

		iso_file.rebind(*node);

		if (iso_file.read(block.data.data(), block.data.size()) != block.data.size())
		{
			return iso_type_status::NOT_ISO;
		}

		blocks.emplace_back(std::move(block));
	}

	return blocks.empty() ? iso_type_status::ERROR_OPENING_KEY : iso_type_status::REDUMP_ISO;
}

// True when any of the well known files does not carry its magic value in the clear, which only a still encrypted
// image can do: a decrypted one has every one of them readable just as it lies on the disc
static bool is_any_block_encrypted(const std::vector<iso_magic_block>& blocks)
{
	return std::any_of(blocks.begin(), blocks.end(), [](const iso_magic_block& block)
	{
		return std::memcmp(block.magic.data(), block.data.data(), block.magic.size()) != 0;
	});
}

// A key is only the right one once it decrypts every well known file the image holds. Trusting a single one would be
// far too easy to hit by chance on a magic value as short as the three bytes of an "EBOOT.BIN"
static bool decrypts_all_blocks(aes_context& aes_ctx, std::vector<iso_magic_block>& blocks)
{
	// The plaintext of every block lands here in turn, and always whole: nothing of the previous one is left
	// behind to be compared by mistake
	std::array<u8, ISO_MAGIC_BLOCK_SIZE> dec_blk;

	return std::all_of(blocks.begin(), blocks.end(), [&aes_ctx, &dec_blk](iso_magic_block& block)
	{
		return decrypt_data(aes_ctx, block.offset, block.data, dec_blk, ISO_MAGIC_BLOCK_SIZE) &&
			std::memcmp(block.magic.data(), dec_blk.data(), block.magic.size()) == 0;
	});
}

iso_type_status iso_file_decryption::get_key(const std::string& key_path, aes_context* aes_ctx)
{
	return get_key(fs::file(key_path), key_path, aes_ctx);
}

iso_type_status iso_file_decryption::get_key(const fs::file& key_file, std::string_view key_name, aes_context* aes_ctx)
{
	// If no ".dkey" and ".key" file exists
	if (!key_file)
	{
		return iso_type_status::ERROR_OPENING_KEY;
	}

	std::array<char, 32> key_str {};
	std::array<u8, 16> key {};

	const u64 key_len = key_file.read(key_str.data(), key_str.size());

	if (key_len == key_str.size() || key_len == key.size())
	{
		// If the key read from the key file is 16 bytes long instead of 32, consider the file as
		// binary (".key") and so not needing any further conversion from hex string to bytes
		if (key_len == key.size())
		{
			std::memcpy(key.data(), key_str.data(), key.size());
		}
		else
		{
			std::string error;
			hex_to_bytes(key.data(), std::string_view(key_str.data(), key_str.size()), key_str.size(), &error);

			if (!error.empty())
			{
				iso_log.error("get_key(%s): %s", key_name, error);
				return iso_type_status::ERROR_PROCESSING_KEY;
			}
		}

		aes_context aes_dec {};

		// If "aes_ctx" not requested
		if (!aes_ctx)
		{
			aes_ctx = &aes_dec;
		}

		// Create the decryption context. If the context is successfully created, fill in "aes_ctx"
		// (if requested) and return REDUMP_ISO
		if (aes_setkey_dec(aes_ctx, key.data(), 128) == 0)
		{
			return iso_type_status::REDUMP_ISO;
		}
	}

	return iso_type_status::ERROR_PROCESSING_KEY;
}

iso_type_status iso_file_decryption::retrieve_key(iso_archive& archive, std::string& key_path, aes_context& aes_ctx, bool& content_encrypted)
{
	std::vector<iso_magic_block> blocks;

	content_encrypted = false;

	if (const iso_type_status status = read_magic_blocks(archive, archive.m_source, archive.m_raw_device, blocks); status != iso_type_status::REDUMP_ISO)
	{
		return status;
	}

	// The very same blocks tell an image that needs no key at all from one whose key is simply missing: a decrypted
	// image carries its magic values in the clear. No key can ever match such an image, so the scan below is
	// pointless on it, and skipping it spares opening every file of a folder that commonly holds thousands of them
	content_encrypted = is_any_block_encrypted(blocks);

	if (!content_encrypted)
	{
		return iso_type_status::ERROR_OPENING_KEY;
	}

	//
	// Scan all the key files present in the redump keys folder, decrypt the blocks read above and test them for a
	// match with the magic value of the file each of them comes from
	//

	// A keys folder commonly holds thousands of files: build its path once instead of on every entry
	const std::string key_dir = rpcs3::utils::get_redump_key_dir();

	std::vector<fs::dir_entry> entries;

	for (auto&& dir_entry : fs::dir(key_dir))
	{
		// Prefetch entries, it is unsafe to keep fs::dir for a long time or for many operations
		entries.emplace_back(std::move(dir_entry));
	}

	for (const fs::dir_entry& dir_entry : entries)
	{
		if (dir_entry.is_directory || dir_entry.name == "." || dir_entry.name == "..")
		{
			continue;
		}

		// Assigning in place keeps the buffer the previous entry already grew
		key_path.assign(key_dir).append(dir_entry.name);

		// If no valid key is present on the file
		if (get_key(key_path, &aes_ctx) != iso_type_status::REDUMP_ISO)
		{
			continue;
		}

		if (decrypts_all_blocks(aes_ctx, blocks))
		{
			return iso_type_status::REDUMP_ISO;
		}
	}

	// Nothing matched: leave no path behind, or the caller would report the last file tried as the key it missed
	key_path.clear();

	return iso_type_status::ERROR_OPENING_KEY;
}

void iso_file_decryption::verify_key_file(iso_archive& archive)
{
	std::vector<iso_magic_block> blocks;

	if (m_region_info.size() <= 1 || read_magic_blocks(archive, archive.m_source, archive.m_raw_device, blocks) != iso_type_status::REDUMP_ISO)
	{
		return;
	}

	if (!is_any_block_encrypted(blocks))
	{
		// The content lies in the clear, so the key is not needed: keeping it would run every read through the
		// decryption and turn readable data into garbage, which is what a key file left next to a decrypted dump does
		iso_log.warning("verify_key_file: The image is not encrypted, the key file found for it is ignored: '%s'", archive.path());

		m_enc_type = iso_encryption_type::NONE; // RESET ENCRYPTION TYPE: NONE
		m_key_status = iso_key_status::OK;

		return;
	}

	if (decrypts_all_blocks(m_aes_dec, blocks))
	{
		m_key_status = iso_key_status::OK;

		return;
	}

	m_key_status = iso_key_status::INVALID;

	iso_log.error("verify_key_file: The key file found for the image does not decrypt it: '%s'", archive.path());
}

iso_type_status iso_file_decryption::check_type(const std::string& path, std::string* key_path, aes_context* aes_ctx)
{
	if (!is_iso_file(path))
	{
		return iso_type_status::NOT_ISO;
	}

	return find_key(path, key_path, aes_ctx);
}

iso_type_status iso_file_decryption::find_key(const std::string& path, std::string* key_path, aes_context* aes_ctx)
{
	// Remove file extension from file path
	const usz ext_pos = path.rfind('.');
	const std::string name_path = ext_pos == umax ? path : path.substr(0, ext_pos);

	// Detect file name (with no parent folder and no file extension)
	const usz name_pos = name_path.rfind('/');
	const std::string name = name_pos == umax ? name_path : name_path.substr(name_pos);

	const std::array<std::string, 4> key_paths {
		name_path + ".dkey",
		name_path + ".key",
		rpcs3::utils::get_redump_key_dir() + name + ".dkey",
		rpcs3::utils::get_redump_key_dir() + name + ".key"
	};

	for (const std::string& path : key_paths)
	{
		if (fs::is_file(path))
		{
			if (key_path)
			{
				*key_path = path;
			}

			return get_key(path, aes_ctx);
		}
	}

	return iso_type_status::ERROR_OPENING_KEY;
}

bool iso_file_decryption::init(const std::string& path, iso_archive* archive)
{
	// Reset attributes first
	m_enc_type = iso_encryption_type::NONE;
	m_region_info.clear();

	//
	// Store the ISO region information (needed by both the "Redump" type (only on "decrypt()" method) and "3k3y" type)
	//

	iso_file iso_file = archive
		? ::iso_file(archive->m_source, archive->m_raw_device, { .name = path, .extents = {{0, archive->m_source->size()}} })
		: ::iso_file(path);

	if (!is_iso_file(iso_file))
	{
		iso_log.error("init: Failed to recognize ISO file: '%s'", path);
		return false;
	}

	// Reset the file position after it was changed by is_iso_file()
	iso_file.seek(0, fs::seek_set);

	std::array<u8, ISO_SECTOR_SIZE * 2> sec0_sec1;

	if (iso_file.size() < sec0_sec1.size())
	{
		iso_log.error("init: Found only %llu sector(s) (minimum required is 2): '%s'", iso_file.size(), path);
		return false;
	}

	if (iso_file.read(sec0_sec1.data(), sec0_sec1.size()) != sec0_sec1.size())
	{
		iso_log.error("init: Failed to read file: '%s'", path);
		return false;
	}

	// NOTE:
	//
	// Following checks and assigned values are based on PS3 ISO specification.
	// E.g. all even regions (0, 2, 4 etc.) are always unencrypted while the odd ones are encrypted

	const u32 region_count = read_from_ptr<be_t<u32>>(sec0_sec1);

	// Ensure the region count is a proper value
	if (region_count < 1 || region_count > 127) // It's non-PS3ISO
	{
		iso_log.error("init: Failed to read region information (region_count=%lu): '%s'", region_count, path);
		return false;
	}

	m_region_info.resize(region_count * 2 - 1);

	for (usz i = 0; i < m_region_info.size(); i++)
	{
		// Store the region information in address format
		const usz modulo_2 = i % 2;
		m_region_info[i].encrypted = (modulo_2 == 1);
		m_region_info[i].region_first_addr = (i == 0 ? 0ULL : m_region_info[i - 1].region_last_addr + 1ULL);
		m_region_info[i].region_last_addr = (static_cast<u64>(read_from_ptr<be_t<u32>>(sec0_sec1, 12 + (i * 4))) - modulo_2) * ISO_SECTOR_SIZE + ISO_SECTOR_SIZE - 1ULL;
	}

	//
	// Check for Redump type
	//

	iso_type_status status;
	std::string key_path;

	// Set by the key search below, which reads a sector off the image anyway, so that the content is never read twice
	bool content_encrypted = false;

	// If raw device and requested by the caller ("archive" provided), scan the redump keys folder and retrieve
	// (if present) the first key that allows decrypting a sector of the ISO file
	const bool scan_keys_folder = fs::is_optical_raw_device(path) && archive;

	// A key stored in the container of the image comes first, then the key files found the same way as for an image
	const fs::file container_key = archive && archive->container() ? archive->container()->open_key() : fs::file();

	if (scan_keys_folder)
	{
		status = retrieve_key(*archive, key_path, m_aes_dec, content_encrypted);
	}
	else if (container_key)
	{
		key_path = path + " (stored key)";
		status = get_key(container_key, key_path, &m_aes_dec);
	}
	else
	{
		// Try to detect the Redump type. If so, the decryption context is set into "m_aes_dec"
		status = find_key(path, &key_path, &m_aes_dec);
	}

	switch (status)
	{
	case iso_type_status::NOT_ISO:
		iso_log.warning("init: Failed to recognize ISO file: '%s'", path);
		break;
	case iso_type_status::REDUMP_ISO:
		iso_log.warning("init: Found matching key file: '%s'", key_path);
		m_enc_type = iso_encryption_type::REDUMP; // SET ENCRYPTION TYPE: REDUMP
		break;
	case iso_type_status::ERROR_OPENING_KEY:
		if (!key_path.empty())
		{
			iso_log.warning("init: Failed to open key file: '%s'", key_path);
		}
		else
		{
			iso_log.warning("init: Missing key file for ISO file: '%s'", path);
		}
		break;
	case iso_type_status::ERROR_PROCESSING_KEY:
		iso_log.error("init: Failed to process key file: '%s'", key_path);
		break;
	default:
		break;
	}

	//
	// Check for 3k3y type
	//

	// If encryption type is still set to NONE
	if (m_enc_type == iso_encryption_type::NONE)
	{
		// The 3k3y watermarks located at offset 0xF70: (D|E)ncrypted 3K BLD
		static const u8 k3k3y_enc_watermark[16] = {0x45, 0x6E, 0x63, 0x72, 0x79, 0x70, 0x74, 0x65, 0x64, 0x20, 0x33, 0x4B, 0x20, 0x42, 0x4C, 0x44};
		static const u8 k3k3y_dec_watermark[16] = {0x44, 0x6E, 0x63, 0x72, 0x79, 0x70, 0x74, 0x65, 0x64, 0x20, 0x33, 0x4B, 0x20, 0x42, 0x4C, 0x44};

		if (std::memcmp(&k3k3y_enc_watermark[0], &sec0_sec1[0xF70], sizeof(k3k3y_enc_watermark)) == 0)
		{
			// Grab D1 from the 3k3y sector
			u8 key[16];

			std::memcpy(key, &sec0_sec1[0xF80], 0x10);

			// Convert D1 to KEY and generate the "m_aes_dec" context
			u8 key_d1[] = {0x38, 11, 0xcf, 11, 0x53, 0x45, 0x5b, 60, 120, 0x17, 0xab, 0x4f, 0xa3, 0xba, 0x90, 0xed};
			u8 iv_d1[] = {0x69, 0x47, 0x47, 0x72, 0xaf, 0x6f, 0xda, 0xb3, 0x42, 0x74, 0x3a, 0xef, 170, 0x18, 0x62, 0x87};

			aes_context aes_d1;

			if (aes_setkey_enc(&aes_d1, key_d1, 128) == 0)
			{
				if (aes_crypt_cbc(&aes_d1, AES_ENCRYPT, 16, &iv_d1[0], key, key) == 0)
				{
					if (aes_setkey_dec(&m_aes_dec, key, 128) == 0)
					{
						m_enc_type = iso_encryption_type::ENC_3K3Y; // SET ENCRYPTION TYPE: ENC_3K3Y
					}
				}
			}

			if (m_enc_type == iso_encryption_type::NONE) // If encryption type was not set to ENC_3K3Y for any reason
			{
				iso_log.error("init: Failed to set encryption type to ENC_3K3Y: '%s'", path);
			}
		}
		else if (std::memcmp(&k3k3y_dec_watermark[0], &sec0_sec1[0xF70], sizeof(k3k3y_dec_watermark)) == 0)
		{
			m_enc_type = iso_encryption_type::DEC_3K3Y; // SET ENCRYPTION TYPE: DEC_3K3Y
		}
	}

	// An image needing no key at all and one whose key is simply missing both end up with no encryption type set.
	// The key search told the two apart out of the blocks it read anyway, and whatever key it did settle on was
	// tested against them, so that answer is kept here; every other path leaves it unset and only pays if asked
	if (scan_keys_folder)
	{
		m_key_status = m_enc_type == iso_encryption_type::NONE && content_encrypted ? iso_key_status::MISSING : iso_key_status::OK;
	}
	else if (m_enc_type == iso_encryption_type::REDUMP && archive)
	{
		// "check_type" takes a key file at face value for carrying the name of the image. Putting it to the test
		// cannot wait for someone to ask, the way the question below can: whether that key is used at all decides
		// how every later read of the image behaves
		verify_key_file(*archive);
	}

	switch (m_enc_type)
	{
	case iso_encryption_type::REDUMP:
		iso_log.warning("init: Set 'enc type': REDUMP, 'reg count': %u: '%s'", m_region_info.size(), path);
		break;
	case iso_encryption_type::ENC_3K3Y:
		iso_log.warning("init: Set 'enc type': ENC_3K3Y, 'reg count': %u: '%s'", m_region_info.size(), path);
		break;
	case iso_encryption_type::DEC_3K3Y:
		iso_log.warning("init: Set 'enc type': DEC_3K3Y, 'reg count': %u: '%s'", m_region_info.size(), path);
		break;
	case iso_encryption_type::NONE: // If encryption type was not set for any reason
		iso_log.warning("init: Set 'enc type': NONE, 'reg count': %u: '%s'", m_region_info.size(), path);
		break;
	}

	return true;
}

bool iso_file_decryption::set_key_from_d1(iso_archive& archive, const std::array<u8, 16>& disc_key)
{
	// The "D1" of a disc is not the key itself: the key comes out of encrypting it with the very same constants
	// the 3k3y watermark path above uses, since both carry that same field of the disc
	static constexpr u8 key_d1[] = {0x38, 0x0b, 0xcf, 0x0b, 0x53, 0x45, 0x5b, 0x3c, 0x78, 0x17, 0xab, 0x4f, 0xa3, 0xba, 0x90, 0xed};
	static constexpr u8 iv_d1[] = {0x69, 0x47, 0x47, 0x72, 0xaf, 0x6f, 0xda, 0xb3, 0x42, 0x74, 0x3a, 0xef, 0xaa, 0x18, 0x62, 0x87};

	u8 key[16];
	u8 iv[16];

	std::memcpy(key, disc_key.data(), sizeof(key));
	std::memcpy(iv, iv_d1, sizeof(iv));

	aes_context aes_d1;

	if (aes_setkey_enc(&aes_d1, key_d1, 128) != 0 || aes_crypt_cbc(&aes_d1, AES_ENCRYPT, sizeof(key), iv, key, key) != 0 ||
		aes_setkey_dec(&m_aes_dec, key, 128) != 0)
	{
		iso_log.error("set_key_from_d1: Failed to derive the decryption key from the disc key");
		return false;
	}

	const iso_encryption_type prev_enc_type = m_enc_type;
	const std::optional<iso_key_status> prev_key_status = m_key_status;

	// The regions of the image are already known: only its type was left as "not encrypted" for the lack of a key
	m_enc_type = iso_encryption_type::REDUMP;
	m_key_status = iso_key_status::OK;

	std::vector<iso_magic_block> blocks;

	// Nothing else tells a "D1" belonging to another disc apart from the right one, and an image read back
	// through a wrong key hands out noise for every single one of its files
	if (m_region_info.size() > 1 && read_magic_blocks(archive, archive.m_source, archive.m_raw_device, blocks) == iso_type_status::REDUMP_ISO &&
		!decrypts_all_blocks(m_aes_dec, blocks))
	{
		m_enc_type = prev_enc_type;
		m_key_status = prev_key_status;

		iso_log.error("set_key_from_d1: The disc key does not decrypt the image: '%s'", archive.path());

		return false;
	}

	return !m_region_info.empty();
}

iso_key_status iso_file_decryption::get_key_status(iso_archive& archive)
{
	if (m_key_status)
	{
		return *m_key_status;
	}

	m_key_status = iso_key_status::OK;

	std::vector<iso_magic_block> blocks;

	// Only an image left with no key at all can still be hiding something: the key file of one that has it was put to
	// the test back when it was set up, since that decides how every read behaves. A single region means the image
	// declares nothing but region 0, and the even ones are never encrypted, so there is nothing to look at there
	if (m_enc_type == iso_encryption_type::NONE && m_region_info.size() > 1 &&
		read_magic_blocks(archive, archive.m_source, archive.m_raw_device, blocks) == iso_type_status::REDUMP_ISO && is_any_block_encrypted(blocks))
	{
		m_key_status = iso_key_status::MISSING;

		iso_log.error("get_key_status: The image is encrypted and no matching decryption key was found: '%s'", archive.path());
	}

	return *m_key_status;
}

bool iso_file_decryption::decrypt(u64 offset, const std::span<u8> buffer, const std::string& name)
{
	// If it's a non-encrypted type, nothing more to do
	if (m_enc_type == iso_encryption_type::NONE)
	{
		return true;
	}

	// If it's a 3k3y ISO and data at offset 0xF70 is being requested, we should null it out
	if (m_enc_type == iso_encryption_type::DEC_3K3Y || m_enc_type == iso_encryption_type::ENC_3K3Y)
	{
		constexpr u64 range_start = 0xF70ULL;
		constexpr u64 range_end = 0x1070ULL;
		constexpr u64 range = range_end - range_start;

		const u64 buffer_size = buffer.size();

		ensure(offset <= (u64{umax} - buffer_size)); // Check for overflow
		const u64 buffer_end = offset + buffer_size;

		if (buffer_end > range_start && offset < range_end)
		{
			// Zero out the 0xF70 - 0x1070 overlap
			const u64 buf_overlap_start = offset < range_start ? range_start - offset : 0;
			const u64 buf_overlap_end = buffer_end < range_end ? buffer_size : range;

			std::memset(&buffer[buf_overlap_start], 0x00, buf_overlap_end - buf_overlap_start);
		}

		// If it's a decrypted ISO then return, otherwise go on to the decryption logic
		if (m_enc_type == iso_encryption_type::DEC_3K3Y)
		{
			return true;
		}
	}

	// If it's an encrypted type, check if the request lies in an encrypted range
	for (const iso_region_info& info : m_region_info)
	{
		if (offset >= info.region_first_addr && offset <= info.region_last_addr)
		{
			// We found the region, decrypt if needed
			if (!info.encrypted)
			{
				return true;
			}

			// Decrypt the region before sending it back
			decrypt_data(m_aes_dec, offset, buffer, buffer, buffer.size());

			return true;
		}
	}

	iso_log.error("decrypt: %s: LBA request wasn't in the 'm_region_info' for an encrypted ISO? - RP: 0x%lx, RC: 0x%lx, LR: (0x%016lx - 0x%016lx)",
		name,
		offset,
		static_cast<u32>(m_region_info.size()),
		static_cast<u32>(!m_region_info.empty() ? m_region_info.back().region_first_addr : 0),
		static_cast<u32>(!m_region_info.empty() ? m_region_info.back().region_last_addr : 0));

	return true;
}

iso_file_encrypted::iso_file_encrypted(const std::string& path, bs_t<fs::open_mode> mode, const iso_fs_node& node, std::shared_ptr<iso_file_decryption> dec)
	: iso_file(path, mode, node), m_dec(dec)
{
}

u64 iso_file_encrypted::read_at(u64 offset, void* buffer, u64 size)
{
	// IMPORTANT NOTES:
	// - For a raw device, we must use a support buffer aligned (probably enough on multiple of 4), otherwise any read from file will fail.
	//   For that reason, we don't use directly "buffer" (not guaranteeing any alignment)
	// - "iso_file_decryption::decrypt()" method requires that offset and size are multiple of 16 bytes (ciphertext block's size)
	//   and that a previous ciphertext block (used as IV) is read in case offset is not a multiple of ISO_SECTOR_SIZE
	//
	//                                                ----------------------------------------------------------------------
	//                           file on ISO archive: |     '                                           '                  |
	//                                                ----------------------------------------------------------------------
	//                                                      '                                           '
	//                                                      ---------------------------------------------
	//                                              buffer: |                                           |
	//                                                      ---------------------------------------------
	//                                                      '     '                                   ' '
	//                        -------------------------------------------------------------------------------------------------------------------------------------
	//           ISO archive: | sec 0     | sec 1     |xxxxx######'###########'###########'###########'##xxxxxxxxx|           | ...       | sec n-1   | sec n     |
	//                        -------------------------------------------------------------------------------------------------------------------------------------
	// 16 Bytes x block read: |   |   |   |   |   |   |   '#######'###########'###########'###########'###|   |   |   |   |   |   |   |   |   |   |   |   |   |   |
	//                                                '           '                                   '           '
	//                                                | first sec |           inner sec(s)            | last sec  |

	u64 max_size = std::min(size, local_extent_remaining(offset));

	if (max_size == 0)
	{
		return 0;
	}

	const u64 total_size = this->size();
	const u64 archive_first_offset = file_offset(offset);
	const u64 archive_last_offset = archive_first_offset + max_size - 1;
	void* aligned_buf = get_aligned_buf(); // thread-safe buffer

	iso_sector first_sec {};
	first_sec.lba_address = (archive_first_offset / ISO_SECTOR_SIZE) * ISO_SECTOR_SIZE;
	first_sec.offset = archive_first_offset % ISO_SECTOR_SIZE;
	first_sec.size = first_sec.offset + max_size <= ISO_SECTOR_SIZE ? max_size : ISO_SECTOR_SIZE - first_sec.offset;

	iso_sector last_sec {};
	last_sec.lba_address = last_sec.address_aligned = (archive_last_offset / ISO_SECTOR_SIZE) * ISO_SECTOR_SIZE;
	// last_sec.offset = last_sec.offset_aligned = 0; // Always 0 so no need to set and use those attributes
	last_sec.size = (archive_last_offset % ISO_SECTOR_SIZE) + 1;

	//
	// First sector
	//

	u64 offset_aligned_first_out = 0;

	if (!m_raw_device)
	{
		const u64 offset_aligned = first_sec.offset & ~0xF;
		offset_aligned_first_out = (first_sec.offset + first_sec.size) & ~0xF;

		first_sec.offset_aligned = offset_aligned != 0 ? offset_aligned - 16 : 0; // Eventually include the previous block (used as IV)
		first_sec.size_aligned = offset_aligned_first_out != (first_sec.offset + first_sec.size) ?
			offset_aligned_first_out + 16 - first_sec.offset_aligned :
			offset_aligned_first_out - first_sec.offset_aligned;
		first_sec.address_aligned = first_sec.lba_address + first_sec.offset_aligned;
	}
	else
	{
		first_sec.offset_aligned = 0;
		first_sec.size_aligned = ISO_SECTOR_SIZE;
		first_sec.address_aligned = first_sec.lba_address;
	}

	u64 total_read = m_file->read_at(first_sec.address_aligned, &reinterpret_cast<u8*>(aligned_buf)[first_sec.offset_aligned], first_sec.size_aligned);

	m_dec->decrypt(first_sec.address_aligned, {&reinterpret_cast<u8*>(aligned_buf)[first_sec.offset_aligned], first_sec.size_aligned}, m_meta.name);
	std::memcpy(buffer, &reinterpret_cast<u8*>(aligned_buf)[first_sec.offset], first_sec.size);

	const u64 sector_count = (last_sec.lba_address - first_sec.lba_address) / ISO_SECTOR_SIZE + 1;

	if (sector_count < 2) // If no more sector(s)
	{
		if (total_read != first_sec.size_aligned)
		{
			iso_log.error("read_at: %s: Error reading from file - O: %llu (%llu), S: %llu/%llu/%llu (%llu), TR: %llu", m_meta.name,
				offset, first_sec.address_aligned, first_sec.size_aligned, max_size, size, total_size, total_read);

			return 0;
		}

		// If present, read the remaining chunk of data on next extent
		if (size > max_size && (offset + max_size) < total_size)
		{
			iso_log.warning("read_at: %s: Extent limit reached reading from file (%llu/%llu)", m_meta.name, max_size, size);
			max_size += read_at(offset + max_size, &reinterpret_cast<u8*>(buffer)[max_size], size - max_size);
		}

		return max_size;
	}

	//
	// Inner sector(s), if any
	//

	if (sector_count > 2) // If inner sector(s) are present
	{
		if (!m_raw_device)
		{
			const u64 inner_sector_size = (sector_count - 2) * ISO_SECTOR_SIZE;

			total_read += m_file->read_at(first_sec.lba_address + ISO_SECTOR_SIZE, &reinterpret_cast<u8*>(buffer)[first_sec.size], inner_sector_size);

			m_dec->decrypt(first_sec.lba_address + ISO_SECTOR_SIZE, {&reinterpret_cast<u8*>(buffer)[first_sec.size], inner_sector_size}, m_meta.name);
		}
		else
		{
			const u64 inner_sector_size = (sector_count - 2) * ISO_SECTOR_SIZE;

			for (u64 inner_sector_offset = 0; inner_sector_offset < inner_sector_size;)
			{
				const u64 block_size = std::min<u64>(inner_sector_size - inner_sector_offset, ISO_RAW_READ_SIZE);

				total_read += m_file->read_at(first_sec.lba_address + ISO_SECTOR_SIZE + inner_sector_offset, aligned_buf, block_size);

				m_dec->decrypt(first_sec.lba_address + ISO_SECTOR_SIZE + inner_sector_offset, {reinterpret_cast<u8*>(aligned_buf), block_size}, m_meta.name);
				std::memcpy(&reinterpret_cast<u8*>(buffer)[first_sec.size + inner_sector_offset], aligned_buf, block_size);

				inner_sector_offset += block_size;
			}
		}
	}

	//
	// Last sector
	//

	if (!m_raw_device)
	{
		offset_aligned_first_out = last_sec.size & ~0xF;

		last_sec.size_aligned = offset_aligned_first_out != last_sec.size ? offset_aligned_first_out + 16 : offset_aligned_first_out;
	}
	else
	{
		last_sec.size_aligned = ISO_SECTOR_SIZE;
	}

	total_read += m_file->read_at(last_sec.address_aligned, aligned_buf, last_sec.size_aligned);

	m_dec->decrypt(last_sec.address_aligned, {reinterpret_cast<u8*>(aligned_buf), last_sec.size_aligned}, m_meta.name);
	std::memcpy(&reinterpret_cast<u8*>(buffer)[max_size - last_sec.size], aligned_buf, last_sec.size);

	//
	// As last, check for an unlikely reading error (decoding also failed due to use of partially initialized buffer)
	//

	if (total_read != first_sec.size_aligned + last_sec.size_aligned + (sector_count - 2) * ISO_SECTOR_SIZE)
	{
		iso_log.error("read_at: %s: Error reading from file - O: %llu (%llu), S: %llu/%llu/%llu (%llu), TR: %llu/%llu", m_meta.name,
			offset, first_sec.address_aligned, last_sec.size_aligned, max_size, size, total_size,
			total_read, ISO_SECTOR_SIZE + ISO_SECTOR_SIZE + (sector_count - 2) * ISO_SECTOR_SIZE);

		return 0;
	}

	// If present, read the remaining chunk of data on next extent
	if (size > max_size && (offset + max_size) < total_size)
	{
		iso_log.warning("read_at: %s: Extent limit reached reading from file (%llu/%llu)", m_meta.name, max_size, size);
		max_size += read_at(offset + max_size, &reinterpret_cast<u8*>(buffer)[max_size], size - max_size);
	}

	return max_size;
}

template<typename T>
inline T retrieve_endian_int(const u8* buf)
{
	T out {};

	if constexpr (std::endian::little == std::endian::native)
	{
		// First half = little-endian copy
		std::memcpy(&out, buf, sizeof(T));
	}
	else
	{
		// Second half = big-endian copy
		std::memcpy(&out, buf + sizeof(T), sizeof(T));
	}

	return out;
}

// Assumed that directory entry is at file head
static std::optional<iso_fs_metadata> iso_read_directory_entry(fs::file& entry, bool& read_error, bool names_in_ucs2 = false)
{
	read_error = true;
	const auto start_pos = entry.pos();
	u8 entry_length = 0;

	if (!entry.read(entry_length))
	{
		return std::nullopt;
	}

	if (entry_length == 0)
	{
		// Zero marks sector padding, not an unreadable directory record.
		read_error = false;
		return std::nullopt;
	}

	// Batch this set of file reads. This reduces overall time spent in iso_read_directory_entry by ~41%
#pragma pack(push, 1)
	struct iso_entry_header
	{
		//u8 entry_length; // Handled separately
		u8 extended_attribute_length;
		u8 start_sector[8];
		u8 file_size[8];
		u8 year;
		u8 month;
		u8 day;
		u8 hour;
		u8 minute;
		u8 second;
		u8 timezone_value;
		u8 flags;
		u8 file_unit_size;
		u8 interleave;
		u8 volume_sequence_number[4];
		u8 file_name_length;
		//u8 file_name[file_name_length]; // Handled separately
	};
#pragma pack(pop)
	static_assert(sizeof(iso_entry_header) == 32);

	iso_entry_header header{};

	if (entry_length < 1 + sizeof(header) || !entry.read(header)
		|| header.file_name_length > entry_length - 1 - sizeof(header))
	{
		return std::nullopt;
	}

	const u32 start_sector = retrieve_endian_int<u32>(header.start_sector);
	const u32 file_size = retrieve_endian_int<u32>(header.file_size);

	// The recorded ECMA-119 date holds the local time of the recorder, paired with its offset from GMT.
	// std::chrono::sys_days is anchored to the UNIX epoch, so the host time zone never enters the result.
	const std::chrono::year_month_day file_date
	{
		std::chrono::year{1900 + header.year},
		std::chrono::month{header.month},
		std::chrono::day{header.day}
	};

	// The offset from GMT is stored as a signed number of 15 minute intervals (ECMA-119 9.1.5),
	// so it has to be subtracted from the recorded local time in order to obtain UTC
	const auto file_time = std::chrono::sys_days{file_date} + std::chrono::hours{header.hour} + std::chrono::minutes{header.minute}
		+ std::chrono::seconds{header.second} - std::chrono::minutes{static_cast<s8>(header.timezone_value) * 15};

	const std::time_t date_time = static_cast<std::time_t>(file_time.time_since_epoch().count());

	// 2nd flag bit indicates whether a given fs node is a directory
	const bool is_directory = header.flags & 0b00000010;
	const bool has_more_extents = header.flags & 0b10000000;

	std::string file_name;

	if (!entry.read(file_name, header.file_name_length))
	{
		iso_log.error("iso_archive: Failed to read file name");
		return std::nullopt;
	}

	if (file_name.size() == 1 && file_name[0] == '\0')
	{
		file_name = ".";
	}
	else if (file_name == "\1")
	{
		file_name = "..";
	}
	else if (names_in_ucs2) // For strings in joliet descriptor
	{
		// Characters are stored in big endian format
		const be_t<u16>* raw = utils::bless<const be_t<u16>>(file_name.data());
		std::u16string utf16;

		utf16.resize(file_name.size() / 2);

		for (usz i = 0; i < utf16.size(); i++)
		{
			utf16[i] = raw[i];
		}

		file_name = utf16_to_utf8(utf16);
	}

	if (file_name.ends_with(";1"))
	{
		file_name.erase(file_name.end() - 2, file_name.end());
	}

	// Strip the trailing dot of ISO9660 names without extension ("NAME."), but keep the parent directory record ("..")
	if (file_name.size() > 1 && file_name != ".." && file_name.ends_with("."))
	{
		file_name.pop_back();
	}

	// Skip the rest of the entry
	entry.seek(entry_length + start_pos);

	read_error = false;
	return iso_fs_metadata
	{
		.name = std::move(file_name),
		.time = date_time,
		.is_directory = is_directory,
		.has_multiple_extents = has_more_extents,
		.extents =
		{
			iso_extent_info
			{
				.start = start_sector,
				.size = file_size
			}
		}
	};
}

static bool iso_form_hierarchy(fs::file& file, iso_fs_node& node, bool use_ucs2_decoding = false, const std::string& parent_path = "")
{
	if (!node.metadata.is_directory)
	{
		return !parent_path.empty();
	}

	const std::string node_path = parent_path + "/" + node.metadata.name;

	if (!parent_path.empty() && !Emu.IsPathInsideDir(node_path, parent_path, false))
	{
		iso_log.error("iso_archive::iso_form_hierarchy: node path outside of parent (parent_path='%s', node_path='%s')", parent_path, node_path);
		return false;
	}

	std::vector<usz> multi_extent_node_indices;

	// Assuming the directory spans a single extent
	const auto& directory_extent = ::at32(node.metadata.extents, 0);
	const u64 start_pos = directory_extent.start * ISO_SECTOR_SIZE;
	const u64 size = file.size();

	if (start_pos > size || directory_extent.size > size - start_pos)
	{
		return false;
	}

	const u64 end_pos = start_pos + directory_extent.size;

	file.seek(start_pos);

	while (file.pos() < end_pos)
	{
		bool read_error = false;
		auto entry = iso_read_directory_entry(file, read_error, use_ucs2_decoding);

		if (read_error || file.pos() > end_pos)
		{
			return false;
		}

		if (!entry)
		{
			const u64 new_sector = (file.pos() / ISO_SECTOR_SIZE) + 1;

			file.seek(new_sector * ISO_SECTOR_SIZE);
			continue;
		}

		bool extent_added = false;

		// Find previous extent and merge into it, otherwise we push this node's index
		for (usz index : multi_extent_node_indices)
		{
			auto& selected_node = ::at32(node.children, index);

			if (selected_node->metadata.name == entry->name)
			{
				// Merge into selected_node
				selected_node->metadata.extents.push_back(::at32(entry->extents, 0));

				extent_added = true;
				break;
			}
		}

		if (extent_added)
		{
			continue;
		}

		if (entry->has_multiple_extents)
		{
			// Haven't pushed entry to node.children yet so node.children::size() == entry_index
			multi_extent_node_indices.push_back(node.children.size());
		}

		node.children.push_back(std::make_unique<iso_fs_node>(iso_fs_node{
			.metadata = std::move(*entry)
		}));
	}

	for (auto& child_node : node.children)
	{
		if (child_node->metadata.name != "." && child_node->metadata.name != "..")
		{
			if (!iso_form_hierarchy(file, *child_node, use_ucs2_decoding, node_path))
			{
				return false;
			}
		}
	}

	return true;
}

u64 iso_fs_metadata::size() const
{
	u64 total_size = 0;

	for (const auto& extent : extents)
	{
		total_size += extent.size;
	}

	return total_size;
}

bool iso_archive::iso_parse_file_system(fs::file& file, iso_fs_node& root, const std::string& path)
{
	u8 descriptor_type = -2;
	bool use_ucs2_decoding = false;

	// Skip the system area: scanning it sector by sector would read 16 sectors (a physical read each, on an optical
	// drive) only to find boot data, which could even be mistaken for a volume descriptor.
	// NOTE: the caller already verified the standard identifier is right here
	file.seek(ISO_DESCRIPTORS_OFFSET);

	do
	{
		const auto descriptor_start = file.pos();

		if (!file.read(descriptor_type))
		{
			iso_log.error("iso_parse_file_system: Failed to read volume descriptor: '%s'", path);
			return false;
		}

		// 1 = primary vol descriptor, 2 = joliet SVD
		if (descriptor_type == 1 || descriptor_type == 2)
		{
			use_ucs2_decoding = descriptor_type == 2;

			// Skip the rest of descriptor's data
			file.seek(155, fs::seek_cur);

			bool read_error = false;
			const auto node = iso_read_directory_entry(file, read_error, use_ucs2_decoding);

			if (read_error)
			{
				iso_log.error("iso_parse_file_system: Failed to read root directory record: '%s'", path);
				return false;
			}

			if (node)
			{
				root = iso_fs_node
				{
					.metadata = node.value()
				};
			}
		}

		file.seek(descriptor_start + ISO_SECTOR_SIZE);
	}
	while (descriptor_type != 255 && file.pos() < file.size());

	if (descriptor_type != 255)
	{
		iso_log.error("iso_parse_file_system: Corrupt ISO file system '%s': Volume Descriptor Set Terminator not found", path);
		return false;
	}

	if (!iso_form_hierarchy(file, root, use_ucs2_decoding))
	{
		iso_log.error("iso_parse_file_system: Corrupt ISO file system '%s': Failed to form hierarchy", path);
		return false;
	}

	return true;
}

iso_archive::iso_archive(const std::string& path)
{
	m_path = path;
	m_container = open_iso_container(path);

	if (m_container && !m_container->is_image())
	{
		if (!m_container->form_hierarchy(m_root))
		{
			iso_log.error("iso_archive: Corrupt container '%s': Failed to form hierarchy", path);
			invalidate();
			return;
		}

		// The files of a disc folder layout are never encrypted
		m_dec = std::make_shared<iso_file_decryption>();
		return;
	}

	bool is_chd = false;

	if (m_container)
	{
		m_source = std::make_shared<fs::file>(m_container->open_image());
	}
	else
	{
		// "m_path" is updated with the raw device path in case "path" points to a BD drive
		m_raw_device = fs::get_optical_raw_device(path, &m_path);
		m_source = open_iso_source(m_path, m_raw_device, &is_chd);
	}

	::iso_file probe(m_source, m_raw_device, { .name = m_path, .extents = {{0, *m_source ? m_source->size() : 0}} });

	// Recognize and parse the same opened source, including optical drives.
	if (!is_iso_file(probe))
	{
		iso_log.error("iso_archive: Failed to recognize ISO file: '%s'", path);
		invalidate();
		return;
	}

	fs::file iso_file(std::make_unique<::iso_file>(std::move(probe)));

	if (!iso_parse_file_system(iso_file, m_root, path))
	{
		invalidate();
		return;
	}

	// Only when the archive object is fully set, we can finally initialize the decryption object needing the archive object
	m_dec = std::make_shared<iso_file_decryption>();

	if (is_chd)
	{
		// CHDs expose decrypted bytes. Never activate decryption from a sidecar key.
		std::array<char, 16> watermark{};
		if (m_source->read_at(0xF70, watermark.data(), watermark.size()) != watermark.size()
			|| std::memcmp(watermark.data(), "Encrypted 3K BLD", 16) == 0)
		{
			iso_log.error("iso_archive: Encrypted or unreadable CHD is unsupported: '%s'", path);
			invalidate();
		}
		return;
	}

	if (!m_dec->init(m_path, this))
	{
		iso_log.error("iso_archive: Corrupt ISO file '%s': Decryption failed", path);
		invalidate();
		return;
	}
}

bool iso_archive::set_disc_key(const std::array<u8, 16>& disc_key)
{
	return m_dec && m_dec->set_key_from_d1(*this, disc_key);
}

iso_fs_node* iso_archive::retrieve(const std::string& path)
{
	if (path.empty() || !is_valid())
	{
		return nullptr;
	}

	const std::string_view path_sv = path;

	usz start = 0;
	usz end = path_sv.find_first_of(fs::delim);

	std::stack<iso_fs_node*> search_stack;

	search_stack.push(&m_root);

	do
	{
		if (search_stack.empty())
		{
			return nullptr;
		}

		const auto* top_entry = search_stack.top();

		if (end == umax)
		{
			end = path.size();
		}

		const std::string_view path_component = path_sv.substr(start, end - start);

		bool found = false;

		// An empty component names the current node, as "." does (e.g. "dir//name" resolves as "dir/name")
		if (path_component.empty() || path_component == ".")
		{
			found = true;
		}
		else if (path_component == "..")
		{
			search_stack.pop();

			found = true;
		}
		else
		{
			for (const auto& entry : top_entry->children)
			{
				if (entry->metadata.name == path_component)
				{
					search_stack.push(entry.get());

					found = true;
					break;
				}
			}
		}

		if (!found)
		{
			return nullptr;
		}

		start = end + 1;
		end = path_sv.find_first_of(fs::delim, start);
	}
	while (start < path.size());

	if (search_stack.empty())
	{
		return nullptr;
	}

	return search_stack.top();
}

void iso_archive::invalidate()
{
	m_root = {};
	m_dec.reset();
	m_source.reset();
}

bool iso_archive::is_valid() const
{
	return !m_root.metadata.name.empty();
}

bool iso_archive::exists(const std::string& path)
{
	return retrieve(path) != nullptr;
}

bool iso_archive::is_file(const std::string& path)
{
	const auto file_node = retrieve(path);

	if (!file_node)
	{
		return false;
	}

	return !file_node->metadata.is_directory;
}

std::unique_ptr<fs::file_base> iso_archive::get_iso_file(const std::string&, bs_t<fs::open_mode> mode, const iso_fs_node& node)
{
	if (mode & (fs::write + fs::create + fs::trunc + fs::append))
	{
		fs::g_tls_error = fs::error::readonly;
		return nullptr;
	}

	if (!is_valid())
	{
		return nullptr;
	}

	if (m_container && !m_container->is_image())
	{
		return m_container->open_file(node).release();
	}

	if (m_dec->get_enc_type() == iso_encryption_type::NONE)
	{
		return std::make_unique<iso_file>(m_source, m_raw_device, node.metadata);
	}

	return std::make_unique<iso_file_encrypted>(m_source, m_raw_device, node.metadata, m_dec);
}

std::unique_ptr<fs::file_base> iso_archive::open(const std::string& path)
{
	const auto node = retrieve(path);

	if (!node)
	{
		fs::g_tls_error = fs::error::noent;
		return nullptr;
	}

	return get_iso_file(m_path, fs::read, *node);
}

psf::registry iso_archive::open_psf(const std::string& path)
{
	const auto node = retrieve(path);

	if (!node)
	{
		return psf::registry();
	}

	const fs::file psf_file(get_iso_file(m_path, fs::read, *node));

	return psf::load_object(psf_file, path);
}

iso_file::iso_file(const std::string& path, bs_t<fs::open_mode> mode)
{
	m_file = std::make_shared<fs::file>(path, mode);

	if (!*m_file)
	{
		// Should never happen... TODO: throw something?
		iso_log.error("iso_file: Failed to open file: '%s'", path);
		return;
	}

	m_meta.name = path;
	m_meta.extents.push_back({0, m_file->size()});

	m_raw_device = fs::is_optical_raw_device(path);
}

iso_file::iso_file(const std::string& path, bs_t<fs::open_mode> mode, const iso_fs_node& node)
	: m_meta(node.metadata)
{
	m_file = std::make_shared<fs::file>(path, mode);

	if (!*m_file)
	{
		// Should never happen... TODO: throw something?
		iso_log.error("iso_file: Failed to open file: '%s'", path);
		return;
	}

	m_raw_device = fs::is_optical_raw_device(path);
}

void iso_file::rebind(const iso_fs_node& node)
{
	m_meta = node.metadata;
	m_pos = 0;
}

iso_file::iso_file(std::shared_ptr<fs::file> source, bool raw_device, const iso_fs_metadata& metadata)
	: m_file(std::move(source)), m_meta(metadata), m_raw_device(raw_device)
{
}

iso_file_encrypted::iso_file_encrypted(std::shared_ptr<fs::file> source, bool raw_device, const iso_fs_metadata& metadata, std::shared_ptr<iso_file_decryption> dec)
	: iso_file(std::move(source), raw_device, metadata), m_dec(std::move(dec))
{
}

fs::stat_t iso_file::get_stat()
{
	return fs::stat_t
	{
		.is_directory = false,
		.is_symlink = false,
		.is_writable = false,
		.size = size(),
		.atime = m_meta.time,
		.mtime = m_meta.time,
		.ctime = m_meta.time
	};
}

bool iso_file::trunc(u64 /*length*/)
{
	fs::g_tls_error = fs::error::readonly;
	return false;
}

std::pair<u64, iso_extent_info> iso_file::get_extent_pos(u64 pos) const
{
	ensure(!m_meta.extents.empty());

	auto it = m_meta.extents.begin();

	while (pos >= it->size && it != m_meta.extents.end() - 1)
	{
		pos -= it->size;

		it++;
	}

	return {pos, *it};
}

u64 iso_file::local_extent_remaining(u64 pos) const
{
	const auto [local_pos, extent] = get_extent_pos(pos);

	return local_pos < extent.size ? extent.size - local_pos : 0;
}

u64 iso_file::local_extent_size(u64 pos) const
{
	return get_extent_pos(pos).second.size;
}

// Assumed valid and in bounds
u64 iso_file::file_offset(u64 pos) const
{
	const auto [local_pos, extent] = get_extent_pos(pos);

	return (extent.start * ISO_SECTOR_SIZE) + local_pos;
}

u64 iso_file::read(void* buffer, u64 size)
{
	const auto r = read_at(m_pos, buffer, size);

	m_pos += r;
	return r;
}

u64 iso_file::read_at(u64 offset, void* buffer, u64 size)
{
	u64 max_size = std::min(size, local_extent_remaining(offset));

	if (max_size == 0)
	{
		return 0;
	}

	const u64 total_size = this->size();
	const u64 archive_first_offset = file_offset(offset);

	// If it's not a raw device
	if (!m_raw_device)
	{
		u64 total_read = m_file->read_at(archive_first_offset, buffer, max_size);

		if (total_read != max_size)
		{
			iso_log.error("read_at: %s: Error reading from file - O: %llu (%llu), S: %llu/%llu (%llu), TR: %llu", m_meta.name,
				offset, archive_first_offset, max_size, size, total_size, total_read);

			return 0;
		}

		// If present, read the remaining chunk of data on next extent
		if (size > max_size && (offset + max_size) < total_size)
		{
			iso_log.warning("read_at: %s: Extent limit reached reading from file (%llu/%llu)", m_meta.name, max_size, size);
			max_size += read_at(offset + max_size, &reinterpret_cast<u8*>(buffer)[max_size], size - max_size);
		}

		return max_size;
	}

	// If it's a raw device

	// IMPORTANT NOTE:
	//
	// For a raw device, we must use a support buffer aligned (probably enough on multiple of 4), otherwise any read from file will fail.
	// For that reason, we don't use directly "buffer" (not guaranteeing any alignment)
	//
	//                                                ----------------------------------------------------------------------
	//                           file on ISO archive: |     '                                           '                  |
	//                                                ----------------------------------------------------------------------
	//                                                      '                                           '
	//                                                      ---------------------------------------------
	//                                              buffer: |                                           |
	//                                                      ---------------------------------------------
	//                                                      '     '                                   ' '
	//                        -------------------------------------------------------------------------------------------------------------------------------------
	//           ISO archive: | sec 0     | sec 1     |xxxxx######'###########'###########'###########'##xxxxxxxxx|           | ...       | sec n-1   | sec n     |
	//                        -------------------------------------------------------------------------------------------------------------------------------------
	//                                                '           '                                   '           '
	//                                                | first sec |           inner sec(s)            | last sec  |

	const u64 archive_last_offset = archive_first_offset + max_size - 1;
	iso_sector first_sec, last_sec;
	void* aligned_buf = get_aligned_buf(); // thread-safe buffer

	first_sec.lba_address = (archive_first_offset / ISO_SECTOR_SIZE) * ISO_SECTOR_SIZE;
	first_sec.offset = archive_first_offset % ISO_SECTOR_SIZE;
	first_sec.size = first_sec.offset + max_size <= ISO_SECTOR_SIZE ? max_size : ISO_SECTOR_SIZE - first_sec.offset;

	last_sec.lba_address = last_sec.address_aligned = (archive_last_offset / ISO_SECTOR_SIZE) * ISO_SECTOR_SIZE;
	// last_sec.offset = last_sec.offset_aligned = 0; // Always 0 so no need to set and use those attributes
	last_sec.size = (archive_last_offset % ISO_SECTOR_SIZE) + 1;

	//
	// First sector
	//

	u64 total_read = m_file->read_at(first_sec.lba_address, aligned_buf, ISO_SECTOR_SIZE);

	std::memcpy(buffer, &reinterpret_cast<u8*>(aligned_buf)[first_sec.offset], first_sec.size);

	const u64 sector_count = (last_sec.lba_address - first_sec.lba_address) / ISO_SECTOR_SIZE + 1;

	if (sector_count < 2) // If no more sector(s)
	{
		if (total_read != ISO_SECTOR_SIZE)
		{
			iso_log.error("read_at: %s: Error reading from file - O: %llu (%llu), S: %llu/%llu/%llu (%llu), TR: %llu", m_meta.name,
				offset, first_sec.lba_address, ISO_SECTOR_SIZE, max_size, size, total_size, total_read);

			return 0;
		}

		// If present, read the remaining chunk of data on next extent
		if (size > max_size && (offset + max_size) < total_size)
		{
			iso_log.warning("read_at: %s: Extent limit reached reading from file (%llu/%llu)", m_meta.name, max_size, size);
			max_size += read_at(offset + max_size, &reinterpret_cast<u8*>(buffer)[max_size], size - max_size);
		}

		return max_size;
	}

	//
	// Inner sector(s), if any
	//

	if (sector_count > 2) // If inner sector(s) are present
	{
		const u64 inner_sector_size = (sector_count - 2) * ISO_SECTOR_SIZE;

		for (u64 sector_offset = 0; sector_offset < inner_sector_size;)
		{
			const u64 block_size = std::min<u64>(inner_sector_size - sector_offset, ISO_RAW_READ_SIZE);

			total_read += m_file->read_at(first_sec.lba_address + ISO_SECTOR_SIZE + sector_offset, aligned_buf, block_size);

			std::memcpy(&reinterpret_cast<u8*>(buffer)[first_sec.size + sector_offset], aligned_buf, block_size);

			sector_offset += block_size;
		}
	}

	//
	// Last sector
	//

	total_read += m_file->read_at(last_sec.address_aligned, aligned_buf, ISO_SECTOR_SIZE);

	std::memcpy(&reinterpret_cast<u8*>(buffer)[max_size - last_sec.size], aligned_buf, last_sec.size);

	//
	// As last, check for an unlikely reading error
	//

	if (total_read != ISO_SECTOR_SIZE + ISO_SECTOR_SIZE + (sector_count - 2) * ISO_SECTOR_SIZE)
	{
		iso_log.error("read_at: %s: Error reading from file - O: %llu (%llu), S: %llu/%llu/%llu (%llu), TR: %llu/%llu", m_meta.name,
			offset, first_sec.lba_address, ISO_SECTOR_SIZE, max_size, size, total_size,
			total_read,	ISO_SECTOR_SIZE + ISO_SECTOR_SIZE + (sector_count - 2) * ISO_SECTOR_SIZE);

		return 0;
	}

	// If present, read the remaining chunk of data on next extent
	if (size > max_size && (offset + max_size) < total_size)
	{
		iso_log.warning("read_at: %s: Extent limit reached reading from file (%llu/%llu)", m_meta.name, max_size, size);
		max_size += read_at(offset + max_size, &reinterpret_cast<u8*>(buffer)[max_size], size - max_size);
	}

	return max_size;
}

u64 iso_file::write(const void* /*buffer*/, u64 /*size*/)
{
	fs::g_tls_error = fs::error::readonly;
	return 0;
}

u64 iso_file::seek(s64 offset, fs::seek_mode whence)
{
	const s64 new_pos =
		whence == fs::seek_set ? offset :
		whence == fs::seek_cur ? offset + m_pos :
		whence == fs::seek_end ? offset + size() : -1;

	if (new_pos < 0)
	{
		fs::g_tls_error = fs::error::inval;
		return -1;
	}

	if (file_offset(new_pos) > static_cast<u64>(s64{smax}))
	{
		fs::g_tls_error = fs::error::inval;
		return -1;
	}

	m_pos = new_pos;
	return m_pos;
}

u64 iso_file::size()
{
	u64 extent_sizes = 0;

	for (const auto& extent : m_meta.extents)
	{
		extent_sizes += extent.size;
	}

	return extent_sizes;
}

void iso_file::release()
{
	m_file.reset();
}

bool iso_dir::read(fs::dir_entry& entry)
{
	if (m_pos < m_node.children.size())
	{
		const auto& selected = m_node.children[m_pos].get()->metadata;

		entry.name = selected.name;
		entry.atime = selected.time;
		entry.mtime = selected.time;
		entry.ctime = selected.time;
		entry.is_directory = selected.is_directory;
		entry.is_symlink = false;
		entry.is_writable = false;
		entry.size = selected.size();

		m_pos++;
		return true;
	}

	return false;
}

void iso_dir::rewind()
{
	m_pos = 0;
}

// Cuts the device prefix off a path the virtual file system handed down, leaving the part that names a node of
// the image
static std::string strip_device_prefix(std::string_view path, std::string_view fs_prefix)
{
	if (path.starts_with(fs_prefix))
	{
		path.remove_prefix(fs_prefix.size());
	}

	path = fmt::trim_sv(path, fs::delim);

	// The prefix on its own is the root of the image, the node retrieve() reaches through "."
	if (path.empty())
	{
		return "."s;
	}

	std::string result{path};

	// Reduce each run of delimiters to a single one (e.g. "dir//name" becomes "dir/name")
	result.erase(std::unique(result.begin(), result.end(), [delim = std::string_view{fs::delim}](char a, char b)
	{
		return delim.find(b) != umax && delim.find(a) != umax;
	}), result.end());

	return result;
}

bool iso_device::stat(const std::string& path, fs::stat_t& info)
{
	const std::string relative_path = strip_device_prefix(path, fs_prefix);

	const auto node = m_archive.retrieve(relative_path);

	if (!node)
	{
		fs::g_tls_error = fs::error::noent;
		return false;
	}

	const auto& meta = node->metadata;

	info = fs::stat_t
	{
		.is_directory = meta.is_directory,
		.is_symlink = false,
		.is_writable = false,
		.size = meta.size(),
		.atime = meta.time,
		.mtime = meta.time,
		.ctime = meta.time
	};

	return true;
}

bool iso_device::statfs(const std::string& path, fs::device_stat& info)
{
	const std::string relative_path = strip_device_prefix(path, fs_prefix);

	const auto node = m_archive.retrieve(relative_path);

	if (!node)
	{
		fs::g_tls_error = fs::error::noent;
		return false;
	}

	const u64 size = node->metadata.size();

	info = fs::device_stat
	{
		.block_size = size,
		.total_size = size,
		.total_free = 0,
		.avail_free = 0
	};

	return true;
}

std::unique_ptr<fs::file_base> iso_device::open(const std::string& path, bs_t<fs::open_mode> mode)
{
	const std::string relative_path = strip_device_prefix(path, fs_prefix);

	const auto node = m_archive.retrieve(relative_path);

	if (!node)
	{
		fs::g_tls_error = fs::error::noent;
		return nullptr;
	}

	if (node->metadata.is_directory)
	{
		fs::g_tls_error = fs::error::isdir;
		return nullptr;
	}

	return m_archive.get_iso_file(m_archive.path(), mode, *node);
}

std::unique_ptr<fs::dir_base> iso_device::open_dir(const std::string& path)
{
	const std::string relative_path = strip_device_prefix(path, fs_prefix);

	const auto node = m_archive.retrieve(relative_path);

	if (!node)
	{
		fs::g_tls_error = fs::error::noent;
		return nullptr;
	}

	if (!node->metadata.is_directory)
	{
		// fs::dir::open -> ::readdir should return ENOTDIR when path is pointing to a file instead of a folder.
		fs::g_tls_error = fs::error::notdir;
		return nullptr;
	}

	return std::make_unique<iso_dir>(*node);
}

// Set while an image is loaded, so that a boot failing over its decryption key can be told apart
static atomic_t<iso_key_status> s_iso_key_status = iso_key_status::OK;

void load_iso(const std::string& path)
{
	sys_log.notice("Loading ISO '%s'", path);

	stx::shared_ptr<iso_device> device = stx::make_shared<iso_device>(path);

	s_iso_key_status = device->get_key_status();

	fs::set_virtual_device("iso_overlay_fs_dev", std::move(device));

	vfs::mount("/dev_bdvd/"sv, iso_device::virtual_device_name + "/");
}

void unload_iso()
{
	sys_log.notice("Unloading ISO");

	s_iso_key_status = iso_key_status::OK;

	fs::set_virtual_device("iso_overlay_fs_dev", stx::shared_ptr<iso_device>());
}

iso_key_status get_iso_key_status()
{
	return s_iso_key_status;
}
