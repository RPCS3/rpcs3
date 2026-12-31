#include "iso_test_fixture.h"
#include "Loader/CHD.h"

#include <atomic>
#include <thread>

namespace
{
	// Minimal uncompressed CHDv5
	std::vector<u8> wrap_chd(const std::vector<u8>& image, u32 hunk)
	{
		const u32 hunks = (image.size() + hunk - 1) / hunk;
		const u32 first = (124 + hunks * 4 + hunk - 1) / hunk;
		std::vector<u8> bytes((first + hunks) * hunk);
		auto big = [&](usz offset, u64 value, usz width)
		{
			for (usz i = 0; i < width; i++)
			{
				bytes[offset + width - i - 1] = value >> (8 * i);
			}
		};
		std::memcpy(bytes.data(), "MComprHD", 8);
		big(8, 124, 4);
		big(12, 5, 4);
		big(32, image.size(), 8);
		big(40, 124, 8);
		big(56, hunk, 4);
		big(60, 2048, 4);
		for (u32 i = 0; i < hunks; i++)
		{
			big(124 + i * 4, first + i, 4);
		}
		std::copy(image.begin(), image.end(), bytes.begin() + first * hunk);
		return bytes;
	}

	void save(const std::string& path, const std::vector<u8>& bytes)
	{
		std::ofstream out(path, std::ios::binary);
		out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		ASSERT_TRUE(out.good());
	}

	class observed_source final : public fs::file_base
	{
		fs::file m_file;
		u64& m_reads;
		bool& m_fail;
	public:
		observed_source(const std::string& path, u64& reads, bool& fail)
			: m_file(path), m_reads(reads), m_fail(fail)
		{
		}

		bool trunc(u64) override
		{
			return false;
		}

		u64 write(const void*, u64) override
		{
			return 0;
		}

		u64 read(void*, u64) override
		{
			ADD_FAILURE() << "Backing cursor read";
			return 0;
		}

		u64 seek(s64, fs::seek_mode) override
		{
			ADD_FAILURE() << "Backing cursor seek";
			return umax;
		}

		u64 size() override
		{
			return m_file.size();
		}

		u64 read_at(u64 offset, void* buffer, u64 count) override
		{
			m_reads++;
			if (m_fail)
			{
				std::memset(buffer, 0xee, count);
				return 0;
			}
			return m_file.read_at(offset, buffer, count);
		}
	};
}

TEST_F(iso_test, ChdBoundariesAndMountedLifetime)
{
	m_image.resize(25 * ISO_SECTOR_SIZE); // Logical EOF is inside the last hunk.
	for (u32 hunk : {4096u, 128u * 1024})
	{
		SCOPED_TRACE(hunk);
		const auto chd_path = (m_directory / "disc.chd").string();
		save(chd_path, wrap_chd(m_image, hunk));
		fs::file decoded(open_chd_image(fs::file(chd_path), chd_path));
		ASSERT_TRUE(decoded);
		ASSERT_EQ(decoded.size(), m_image.size());
		for (u64 offset : {0ull, 2047ull, 4095ull, 49151ull, 51199ull, 51200ull, ~0ull})
		{
			std::vector<u8> data(4099, 0x5a);
			const u64 expected = offset < m_image.size() ? std::min<u64>(data.size(), m_image.size() - offset) : 0;
			ASSERT_EQ(decoded.read_at(offset, data.data(), data.size()), expected);
			if (expected)
			{
				EXPECT_TRUE(std::equal(data.begin(), data.begin() + expected, m_image.begin() + offset));
			}
			EXPECT_TRUE(std::all_of(data.begin() + expected, data.end(), [](u8 b)
			{
				return b == 0x5a;
			}));
		}

		u64 physical_size = 0;
		EXPECT_TRUE(is_iso_file(chd_path, &physical_size));
		EXPECT_EQ(physical_size, fs::file(chd_path).size());
		fs::file member;
		{
			iso_archive archive(chd_path);
			ASSERT_TRUE(archive.is_valid());
			member = fs::file(archive.open("TEST.BIN"));
		}
		ASSERT_TRUE(member);
		std::array<char, 3> data{};
		EXPECT_EQ(member.read(data.data(), data.size()), data.size());
		EXPECT_EQ(std::string(data.data(), data.size()), "abc");
	}
}

TEST_F(iso_test, ChdReusesHunkAndInvalidatesItOnFailure)
{
	const auto chd_path = (m_directory / "cache.chd").string();
	save(chd_path, wrap_chd(m_image, 4096));
	u64 reads = 0;
	bool fail = false;
	fs::file source(std::make_unique<observed_source>(chd_path, reads, fail));
	fs::file decoded(open_chd_image(std::move(source), chd_path));
	ASSERT_TRUE(decoded);
	std::array<u8, 2048> data{};
	ASSERT_EQ(decoded.read_at(0, data.data(), data.size()), data.size());
	const auto first_reads = reads;
	ASSERT_EQ(decoded.read_at(2048, data.data(), data.size()), data.size());
	EXPECT_EQ(reads, first_reads);
	fail = true;
	data.fill(0x5a);
	EXPECT_EQ(decoded.read_at(4096, data.data(), data.size()), 0);
	EXPECT_EQ(fs::g_tls_error, fs::error::unknown);
	EXPECT_TRUE(std::all_of(data.begin(), data.end(), [](u8 b)
	{
		return b == 0x5a;
	}));
	fail = false;
	ASSERT_EQ(decoded.read_at(0, data.data(), data.size()), data.size());
	EXPECT_GT(reads, first_reads + 1);
	EXPECT_TRUE(std::equal(data.begin(), data.end(), m_image.begin()));
	fail = true;
	std::array<u8, 8192> crossing;
	crossing.fill(0x5a);
	EXPECT_EQ(decoded.read_at(0, crossing.data(), crossing.size()), 0);
	EXPECT_EQ(fs::g_tls_error, fs::error::unknown);
	EXPECT_TRUE(std::equal(crossing.begin(), crossing.begin() + 4096, m_image.begin()));
	EXPECT_TRUE(std::all_of(crossing.begin() + 4096, crossing.end(), [](u8 b)
	{
		return b == 0x5a;
	}));
}

TEST_F(iso_test, ChdConcurrentCursorAndPositionalReads)
{
	const auto chd_path = (m_directory / "threads.chd").string();
	for (usz i = 0; i < m_image.size(); i++)
	{
		m_image[i] = i % 251;
	}
	save(chd_path, wrap_chd(m_image, 4096));
	fs::file decoded(open_chd_image(fs::file(chd_path), chd_path));
	ASSERT_TRUE(decoded);
	std::array<std::atomic<u32>, 251> counts{};
	std::vector<std::thread> threads;
	for (u32 t = 0; t < 4; t++)
	{
		threads.emplace_back([&]
		{
			u8 byte = 0;
			while (decoded.read(&byte, 1))
			{
				counts[byte]++;
			}
		});
	}
	threads.emplace_back([&]
	{
		std::array<u8, 3073> data{};
		for (u32 i = 0; i < 200; i++)
		{
			const u64 offset = (i * 7919) % (m_image.size() - data.size());
			EXPECT_EQ(decoded.read_at(offset, data.data(), data.size()), data.size());
			EXPECT_TRUE(std::equal(data.begin(), data.end(), m_image.begin() + offset));
		}
	});
	for (auto& thread : threads)
	{
		thread.join();
	}
	for (u32 i = 0; i < counts.size(); i++)
	{
		EXPECT_EQ(counts[i], m_image.size() / 251 + (i < m_image.size() % 251));
	}
	EXPECT_EQ(decoded.pos(), m_image.size());
}

TEST_F(iso_test, ChdRejectsUnsupportedHeaders)
{
	const auto chd_path = (m_directory / "invalid.chd").string();
	for (usz field : {usz{15}, usz{60}, usz{104}, usz{16}})
	{
		auto bytes = wrap_chd(m_image, 4096);
		bytes[field] ^= 1; // Version, unit geometry, parent SHA1, unknown codec.
		save(chd_path, bytes);
		EXPECT_FALSE(open_chd_image(fs::file(chd_path), chd_path));
		EXPECT_FALSE(is_iso_file(chd_path));
	}
}

TEST_F(iso_test, ChdDecryptsEncryptedContent)
{
	auto record = [&](usz offset, std::string_view name, u8 sector, u32 size, u8 flags)
	{
		m_image[offset] = static_cast<u8>(33 + name.size() + (name.size() % 2 == 0));
		m_image[offset + 2] = m_image[offset + 9] = sector;
		for (u32 i = 0; i < 4; i++)
		{
			m_image[offset + 10 + i] = m_image[offset + 17 - i] = static_cast<u8>(size >> (i * 8));
		}
		m_image[offset + 18] = 126;
		m_image[offset + 19] = 9;
		m_image[offset + 20] = 4;
		m_image[offset + 25] = flags;
		m_image[offset + 32] = static_cast<u8>(name.size());
		std::copy(name.begin(), name.end(), m_image.begin() + offset + 33);
	};
	constexpr u32 eboot_sector = 22;
	constexpr u32 eboot_size = 2 * ISO_SECTOR_SIZE;
	record(18 * ISO_SECTOR_SIZE + 2 * 34, "PS3_GAME", 19, ISO_SECTOR_SIZE, 2); // Replaces TEST.BIN
	record(19 * ISO_SECTOR_SIZE, "USRDIR", 21, ISO_SECTOR_SIZE, 2);
	record(21 * ISO_SECTOR_SIZE, "EBOOT.BIN;1", eboot_sector, eboot_size, 0);
	// Two unencrypted regions around an encrypted one holding the executable (sectors 22 and 23).
	m_image[3] = 2;
	m_image[15] = 21;
	m_image[19] = 24;
	m_image[23] = 24;

	std::vector<u8> eboot(eboot_size);
	for (usz i = 0; i < eboot.size(); i++)
	{
		eboot[i] = static_cast<u8>(i % 251);
	}
	std::memcpy(eboot.data(), "SCE", 4);

	std::array<u8, 16> key{};
	for (u8 i = 0; i < key.size(); i++)
	{
		key[i] = i + 1;
	}

	const auto chd_path = (m_directory / "content.chd").string();
	const auto key_path = (m_directory / "content.key").string();
	const auto store = [&](bool encrypted, bool watermark, const std::array<u8, 16>& data_key)
	{
		auto image = m_image;
		std::copy(eboot.begin(), eboot.end(), image.begin() + eboot_sector * ISO_SECTOR_SIZE);
		if (encrypted)
		{
			aes_context aes{};
			ASSERT_EQ(aes_setkey_enc(&aes, data_key.data(), 128), 0);
			for (u32 sector = eboot_sector; sector < eboot_sector + 2; sector++)
			{
				std::array<u8, 16> iv{};
				iv[15] = static_cast<u8>(sector);
				u8* data = image.data() + sector * ISO_SECTOR_SIZE;
				ASSERT_EQ(aes_crypt_cbc(&aes, AES_ENCRYPT, ISO_SECTOR_SIZE, iv.data(), data, data), 0);
			}
		}
		if (watermark)
		{
			std::memcpy(image.data() + 0xF70, "Encrypted 3K BLD", 16);
			std::copy(key.begin(), key.end(), image.begin() + 0xF80); // D1
		}
		save(chd_path, wrap_chd(image, 4096));
	};
	const auto expect_readable = [&](iso_archive& archive)
	{
		ASSERT_TRUE(archive.is_valid());
		EXPECT_EQ(archive.get_key_status(), iso_key_status::OK);
		fs::file member(archive.open("PS3_GAME/USRDIR/EBOOT.BIN"));
		ASSERT_TRUE(member);
		std::vector<u8> data(eboot_size);
		ASSERT_EQ(member.read_at(0, data.data(), data.size()), data.size());
		EXPECT_EQ(data, eboot);
		// Neither end is aligned to a sector or to a cipher block.
		std::array<u8, 100> part{};
		ASSERT_EQ(member.read_at(ISO_SECTOR_SIZE - 37, part.data(), part.size()), part.size());
		EXPECT_TRUE(std::equal(part.begin(), part.end(), eboot.begin() + ISO_SECTOR_SIZE - 37));
	};

	{
		SCOPED_TRACE("missing key");
		store(true, false, key);
		iso_archive archive(chd_path);
		ASSERT_TRUE(archive.is_valid());
		EXPECT_EQ(archive.get_key_status(), iso_key_status::MISSING);
	}
	{
		SCOPED_TRACE("matching key");
		save(key_path, std::vector<u8>(key.begin(), key.end()));
		iso_archive archive(chd_path);
		expect_readable(archive);
	}
	{
		SCOPED_TRACE("key next to decrypted content");
		store(false, false, key);
		iso_archive archive(chd_path);
		expect_readable(archive);
	}
	{
		SCOPED_TRACE("wrong key");
		store(true, false, key);
		save(key_path, std::vector<u8>(16, 0xff));
		iso_archive archive(chd_path);
		ASSERT_TRUE(archive.is_valid());
		EXPECT_EQ(archive.get_key_status(), iso_key_status::INVALID);
	}
	{
		SCOPED_TRACE("3k3y");
		std::filesystem::remove(key_path);
		// The disc key comes out of encrypting D1 with these constants.
		std::array<u8, 16> d1_key{0x38, 0x0b, 0xcf, 0x0b, 0x53, 0x45, 0x5b, 0x3c, 0x78, 0x17, 0xab, 0x4f, 0xa3, 0xba, 0x90, 0xed};
		std::array<u8, 16> d1_iv{0x69, 0x47, 0x47, 0x72, 0xaf, 0x6f, 0xda, 0xb3, 0x42, 0x74, 0x3a, 0xef, 0xaa, 0x18, 0x62, 0x87};
		std::array<u8, 16> disc_key{};
		aes_context aes{};
		ASSERT_EQ(aes_setkey_enc(&aes, d1_key.data(), 128), 0);
		ASSERT_EQ(aes_crypt_cbc(&aes, AES_ENCRYPT, 16, d1_iv.data(), key.data(), disc_key.data()), 0);
		store(true, true, disc_key);
		iso_archive archive(chd_path);
		expect_readable(archive);
	}
}

TEST_F(iso_test, ChdRejectsInvalidInnerIso)
{
	const auto chd_path = (m_directory / "not-iso.chd").string();
	m_image[16 * ISO_SECTOR_SIZE + 1] = 'X';
	save(chd_path, wrap_chd(m_image, 4096));
	EXPECT_TRUE(open_chd_image(fs::file(chd_path), chd_path));
	iso_archive archive(chd_path);
	EXPECT_FALSE(archive.is_valid());
}

TEST_F(iso_test, ChdUnreadableDirectoryRejectsArchive)
{
	const auto chd_path = (m_directory / "truncated.chd").string();
	auto bytes = wrap_chd(m_image, 4096);
	// Keep the descriptors readable, but truncate the directory's hunk.
	bytes.resize(bytes.size() - 6 * ISO_SECTOR_SIZE + 10);
	save(chd_path, bytes);
	ASSERT_TRUE(open_chd_image(fs::file(chd_path), chd_path));
	iso_archive archive(chd_path);
	EXPECT_FALSE(archive.is_valid());
}

TEST_F(iso_test, ChdUnreadableDescriptorRejectsArchive)
{
	const auto chd_path = (m_directory / "descriptor.chd").string();
	auto bytes = wrap_chd(m_image, ISO_SECTOR_SIZE);
	// The probe and primary descriptor remain readable. The terminator points
	// beyond the physical file, so descriptor scanning encounters a read error.
	std::fill_n(bytes.begin() + 124 + 17 * 4, 4, 0xff);
	save(chd_path, bytes);
	ASSERT_TRUE(is_iso_file(chd_path));
	iso_archive archive(chd_path);
	EXPECT_FALSE(archive.is_valid());
}

TEST_F(iso_test, ChdUnicodePathAndContentDetection)
{
	const auto path = m_directory / std::filesystem::path(u8"disc-\u65e5\u672c\u8a9e-\u00e9.data");
	const auto utf8 = path.u8string();
	const std::string name(reinterpret_cast<const char*>(utf8.data()), utf8.size());
	const auto bytes = wrap_chd(m_image, 4096);
	{
		fs::file output(name, fs::rewrite);
		ASSERT_TRUE(output);
		ASSERT_EQ(output.write(bytes.data(), bytes.size()), bytes.size());
	}
	EXPECT_FALSE(is_chd_image(fs::file(m_path)));
	EXPECT_TRUE(is_chd_image(fs::file(name)));
	u64 size = 0;
	ASSERT_TRUE(is_iso_file(name, &size));
	EXPECT_EQ(size, bytes.size());
	iso_archive archive(name);
	ASSERT_TRUE(archive.is_valid());
	fs::file member(archive.open("TEST.BIN"));
	ASSERT_TRUE(member);
	char byte = 0;
	ASSERT_EQ(member.read(&byte, 1), 1);
	EXPECT_EQ(byte, 'a');
}
