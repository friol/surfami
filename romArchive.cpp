
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>

#include "romArchive.h"
#include "thirdparty/miniz/miniz.h"

extern "C"
{
#include "thirdparty/lzma/7z.h"
#include "thirdparty/lzma/7zAlloc.h"
#include "thirdparty/lzma/7zCrc.h"
}

//

struct ArchiveEntry
{
	std::string name;
	unsigned long long size;
	unsigned int index;
};

static std::string toLower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return s;
}

static bool hasExtension(const std::string& name, const char* ext)
{
	const std::string lname = toLower(name);
	const size_t extLen = strlen(ext);
	return (lname.size() >= extLen) && (lname.compare(lname.size() - extLen, extLen, ext) == 0);
}

bool isRomFileName(const std::string& name)
{
	const char* romExtensions[] = { ".sfc", ".smc", ".swc", ".fig", ".bin" };
	for (auto ext : romExtensions)
	{
		if (hasExtension(name, ext)) return true;
	}
	return false;
}

bool isRomArchive(const std::string& path)
{
	return hasExtension(path, ".zip") || hasExtension(path, ".7z");
}

static bool readWholeFile(const std::string& path, std::vector<unsigned char>& data)
{
	std::ifstream file(path, std::ios::binary);
	if (!file) return false;
	data.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	return true;
}

// returns the position in entries of the requested entry, or of the first ROM (biggest file if no ROM) when requested is empty; -1 if not found
static int chooseEntry(const std::vector<ArchiveEntry>& entries, const std::string& requested)
{
	if (!requested.empty())
	{
		for (size_t i = 0;i < entries.size();i++)
		{
			if (entries[i].name == requested) return (int)i;
		}
		return -1;
	}

	int biggest = -1;
	for (size_t i = 0;i < entries.size();i++)
	{
		if (isRomFileName(entries[i].name)) return (int)i;
		if ((biggest == -1) || (entries[i].size > entries[biggest].size)) biggest = (int)i;
	}
	return biggest;
}

//
// zip (miniz)
//

class zipReader
{
public:

	zipReader() { memset(&zip, 0, sizeof(zip)); }
	~zipReader() { if (opened) mz_zip_reader_end(&zip); }

	bool open(const std::vector<unsigned char>& archive)
	{
		opened = mz_zip_reader_init_mem(&zip, archive.data(), archive.size(), 0);
		return opened;
	}

	std::vector<ArchiveEntry> list()
	{
		std::vector<ArchiveEntry> entries;
		const mz_uint numFiles = mz_zip_reader_get_num_files(&zip);
		for (mz_uint i = 0;i < numFiles;i++)
		{
			mz_zip_archive_file_stat st;
			if (!mz_zip_reader_file_stat(&zip, i, &st) || st.m_is_directory) continue;
			entries.push_back({ st.m_filename, st.m_uncomp_size, i });
		}
		return entries;
	}

	bool extract(const ArchiveEntry& entry, std::vector<unsigned char>& data, std::string& errorMsg)
	{
		size_t size = 0;
		void* p = mz_zip_reader_extract_to_heap(&zip, entry.index, &size, 0);
		if (!p)
		{
			errorMsg = std::string("error extracting from zip: ") + mz_zip_get_error_string(mz_zip_get_last_error(&zip));
			return false;
		}
		data.assign((unsigned char*)p, (unsigned char*)p + size);
		mz_free(p);
		return true;
	}

private:

	mz_zip_archive zip;
	bool opened = false;
};

//
// 7z (LZMA SDK)
//

struct CMemInStream
{
	ISeekInStream vt; // must be the first member
	const unsigned char* data;
	size_t size;
	size_t pos;
};

static SRes memInStreamRead(ISeekInStreamPtr pp, void* buf, size_t* size)
{
	CMemInStream* p = (CMemInStream*)pp;
	size_t toRead = std::min(*size, p->size - p->pos);
	memcpy(buf, p->data + p->pos, toRead);
	p->pos += toRead;
	*size = toRead;
	return SZ_OK;
}

static SRes memInStreamSeek(ISeekInStreamPtr pp, Int64* pos, ESzSeek origin)
{
	CMemInStream* p = (CMemInStream*)pp;
	Int64 base = (origin == SZ_SEEK_SET) ? 0 : ((origin == SZ_SEEK_CUR) ? (Int64)p->pos : (Int64)p->size);
	Int64 newPos = base + *pos;
	if ((newPos < 0) || (newPos > (Int64)p->size)) return SZ_ERROR_READ;
	p->pos = (size_t)newPos;
	*pos = newPos;
	return SZ_OK;
}

static std::string utf16ToAscii(const std::vector<UInt16>& name)
{
	std::string res;
	for (UInt16 c : name)
	{
		if (c == 0) break;
		res += (c < 0x80) ? (char)c : '_';
	}
	return res;
}

class sevenZipReader
{
public:

	sevenZipReader()
	{
		allocImp = { SzAlloc, SzFree };
		SzArEx_Init(&db);
	}

	~sevenZipReader()
	{
		SzArEx_Free(&db, &allocImp);
		if (lookStream.buf) ISzAlloc_Free(&allocImp, lookStream.buf);
	}

	bool open(const std::vector<unsigned char>& archive, std::string& errorMsg)
	{
		const size_t kInputBufSize = 1 << 18;

		memStream.vt.Read = memInStreamRead;
		memStream.vt.Seek = memInStreamSeek;
		memStream.data = archive.data();
		memStream.size = archive.size();
		memStream.pos = 0;

		LookToRead2_CreateVTable(&lookStream, False);
		lookStream.buf = (Byte*)ISzAlloc_Alloc(&allocImp, kInputBufSize);
		if (!lookStream.buf)
		{
			errorMsg = "out of memory";
			return false;
		}
		lookStream.bufSize = kInputBufSize;
		lookStream.realStream = &memStream.vt;
		LookToRead2_INIT(&lookStream)

		CrcGenerateTable();

		SRes res = SzArEx_Open(&db, &lookStream.vt, &allocImp, &allocImp);
		if (res != SZ_OK)
		{
			errorMsg = "not a valid 7z file (error " + std::to_string(res) + ")";
			return false;
		}
		return true;
	}

	std::vector<ArchiveEntry> list()
	{
		std::vector<ArchiveEntry> entries;
		for (UInt32 i = 0;i < db.NumFiles;i++)
		{
			if (SzArEx_IsDir(&db, i)) continue;

			std::vector<UInt16> name(SzArEx_GetFileNameUtf16(&db, i, NULL));
			SzArEx_GetFileNameUtf16(&db, i, name.data());
			entries.push_back({ utf16ToAscii(name), SzArEx_GetFileSize(&db, i), i });
		}
		return entries;
	}

	bool extract(const ArchiveEntry& entry, std::vector<unsigned char>& data, std::string& errorMsg)
	{
		UInt32 blockIndex = 0xFFFFFFFF;
		Byte* outBuffer = NULL;
		size_t outBufferSize = 0, offset = 0, outSizeProcessed = 0;

		SRes res = SzArEx_Extract(&db, &lookStream.vt, entry.index, &blockIndex, &outBuffer, &outBufferSize,
			&offset, &outSizeProcessed, &allocImp, &allocImp);
		if (res == SZ_OK)
		{
			data.assign(outBuffer + offset, outBuffer + offset + outSizeProcessed);
		}
		else
		{
			errorMsg = "error extracting from 7z (error " + std::to_string(res) + ")";
		}
		ISzAlloc_Free(&allocImp, outBuffer);
		return res == SZ_OK;
	}

private:

	ISzAlloc allocImp;
	CMemInStream memStream = {};
	CLookToRead2 lookStream = {};
	CSzArEx db;
};

//

template <class Reader>
static bool readEntry(Reader& reader, const std::string& requestedEntry, std::vector<unsigned char>& romData, std::string& entryName, std::string& errorMsg)
{
	std::vector<ArchiveEntry> entries = reader.list();
	int chosen = chooseEntry(entries, requestedEntry);
	if (chosen == -1)
	{
		errorMsg = requestedEntry.empty() ? "archive is empty" : ("[" + requestedEntry + "] not found in archive");
		return false;
	}

	entryName = entries[chosen].name;
	return reader.extract(entries[chosen], romData, errorMsg);
}

bool listArchiveEntries(const std::string& path, std::vector<std::string>& entries, std::string& errorMsg)
{
	std::vector<unsigned char> archive;
	if (!readWholeFile(path, archive))
	{
		errorMsg = "cannot open archive";
		return false;
	}

	std::vector<ArchiveEntry> archiveEntries;
	if (hasExtension(path, ".zip"))
	{
		zipReader reader;
		if (!reader.open(archive))
		{
			errorMsg = "not a valid zip file";
			return false;
		}
		archiveEntries = reader.list();
	}
	else if (hasExtension(path, ".7z"))
	{
		sevenZipReader reader;
		if (!reader.open(archive, errorMsg)) return false;
		archiveEntries = reader.list();
	}
	else
	{
		errorMsg = "unsupported archive type";
		return false;
	}

	entries.clear();
	for (auto& e : archiveEntries) entries.push_back(e.name);
	return true;
}

bool readRomFromArchive(const std::string& path, const std::string& requestedEntry, std::vector<unsigned char>& romData, std::string& entryName, std::string& errorMsg)
{
	std::vector<unsigned char> archive;
	if (!readWholeFile(path, archive))
	{
		errorMsg = "cannot open archive";
		return false;
	}

	if (hasExtension(path, ".zip"))
	{
		zipReader reader;
		if (!reader.open(archive))
		{
			errorMsg = "not a valid zip file";
			return false;
		}
		return readEntry(reader, requestedEntry, romData, entryName, errorMsg);
	}
	if (hasExtension(path, ".7z"))
	{
		sevenZipReader reader;
		if (!reader.open(archive, errorMsg)) return false;
		return readEntry(reader, requestedEntry, romData, entryName, errorMsg);
	}

	errorMsg = "unsupported archive type";
	return false;
}
