/****************************************************************************
**
** Copyright (C) 2021 Takashi Kuwabara.
** Contact: laffile@gmail.com
**
**  This program is free software: you can redistribute it and/or modify
**  it under the terms of the GNU General Public License as published by
**  the Free Software Foundation, either version 2 of the License, or
**  (at your option) any later version.
**
**  This program is distributed in the hope that it will be useful,
**  but WITHOUT ANY WARRANTY; without even the implied warranty of
**  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**  GNU General Public License for more details.
**
**  You should have received a copy of the GNU General Public License
**  along with this program.  If not, see <https://www.gnu.org/licenses/>.
**
****************************************************************************/

#include "TeArchive.h"
#include "archive.h"
#include "archive_entry.h"

#include <QFile>
#include <QDir>
#include <QStringDecoder>
#include <QVarLengthArray>
#include <algorithm>

#ifdef Q_OS_WIN
#include <icu.h>
#else
#include <unicode/ucnv.h>
#include <unicode/ucsdet.h>
#endif

/**
 * @file TeArchive.cpp
 * @brief Implementation of TeArchive.
 * @ingroup utility
 */

/**
 * @file TeArchive.cpp
 * @brief Implementation of TeArchive.
 * @ingroup utility
 */

/*!
	\namespace TeArchive
	\ingroup utility
	\brief This namespace provide operation classes for archive.

	This namespace provide operation classes for archive.
	These classes are depend on libarchive and provide it's functionarity.

	\li Example for extract from archive.
		\code
			TeArchive::Reader reader;
			reader.open("archive.zip");
			reader.extractAll("destination_path");
			reader.close();
		\endcode
	\li Example for create archive.
		\code
			TeArchive::Writer writer;
			writer.addEntry("target","path_in_archive");
			writer.archive("archive.zip",TeArchive::AR_ZIP);
		\endcode

 */

namespace {

	/*!
		\internal 

		Resource data for utility functions for libarchive.
		this class is sent to utility functions through client_data parameter.
		this class is setup by helper funtions open_read_archive() and open_write_archive().
		don't touch member variable directory.
	*/
	class QtArchiveResource
	{
	public:
		QtArchiveResource() { buffer = new char[buffer_size]; }
		~QtArchiveResource() { delete[] buffer; }
		QFile file;
		static const int buffer_size = 1024 * 128;
		char* buffer;
	};

	/*!
		\internal 

		This class is information object for libarchive.
		helper functions access to libarchive object through this class.
		don't touch member variable directory.
	 */
	class QtArchiveInfo
	{
	public:
		QtArchiveInfo() : ar(Q_NULLPTR), entry(Q_NULLPTR){}
		struct archive *ar;
		struct archive_entry *entry;
		QtArchiveResource res;
	};

	/*!
		\internal

		Decode a byte string using an ICU converter (e.g. "cp932").
		Returns an empty string on failure.
	 */
	QString decode_icu(const QByteArray& bytes, const char* encoding)
	{
		if (bytes.isEmpty()) {
			return QString();
		}
		UErrorCode status = U_ZERO_ERROR;
		UConverter* conv = ucnv_open(encoding, &status);
		if (U_FAILURE(status) || conv == nullptr) {
			return QString();
		}
		int32_t cap = bytes.size() * 2 + 1;
		QVarLengthArray<UChar> buf(cap);
		int32_t len = ucnv_toUChars(conv, buf.data(), cap, bytes.constData(), bytes.size(), &status);
		ucnv_close(conv);
		if (U_FAILURE(status)) {
			return QString();
		}
		return QString::fromUtf16(reinterpret_cast<const char16_t*>(buf.data()), len);
	}

	/*!
		\internal

		Decode an archive entry path name.

		ZIP archives store file names either in UTF-8 (general-purpose bit 11) or
		in a legacy code page; on Japanese systems this is typically Shift-JIS
		(CP932).  This helper decodes raw bytes as UTF-8 when they form a valid
		UTF-8 sequence and falls back to CP932 otherwise.
	 */
	QString decode_entry_name(struct archive_entry* entry)
	{
		const char* p_raw = archive_entry_pathname(entry);
		QByteArray raw = (p_raw != nullptr) ? QByteArray(p_raw) : QByteArray();

		if (raw.isEmpty()) {
			const wchar_t* p_wide = archive_entry_pathname_w(entry);
			if (p_wide != nullptr) {
				return QString::fromWCharArray(p_wide);
			}
			return QString();
		}

		// Valid UTF-8 (includes pure ASCII) -> decode as UTF-8.
		QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
		QString utf8 = decoder.decode(raw);
		if (!decoder.hasError()) {
			return utf8;
		}

		// Otherwise assume a legacy Japanese code page (Shift-JIS / CP932).
		QString sjis = decode_icu(raw, "cp932");
		if (!sjis.isEmpty()) {
			return sjis;
		}

		return QString::fromLocal8Bit(raw);
	}


	extern "C" int qt_read_open_callback(struct archive *a, void *client_data)
	{
		QtArchiveResource * qas = static_cast<QtArchiveResource*>(client_data);
		int result = ARCHIVE_OK;

		if (!qas->file.exists()) {
			result = ARCHIVE_FATAL;
			archive_set_error(a, EINVAL, "File not found.");
		}
		else if (!qas->file.open(QFile::ReadOnly)) {
			result = ARCHIVE_FATAL;
			archive_set_error(a, EINVAL, qas->file.errorString().toUtf8());
		}
		return result;
	}

	/*!
		\internal

		Provide operation for "close file" to libarchive.

		\param a not using here.
		\param client_data it is expected "Pointer of QtArchvieResource".
	*/
	extern "C" int qt_close_callback(struct archive* /*a*/, void *client_data)
	{
		QtArchiveResource * qas = static_cast<QtArchiveResource*>(client_data);

		qas->file.close();
		return ARCHIVE_OK;
	}

	/*!
		\internal

		Provide operation for "sequencial read data of file" to libarchive.

		\param a state structure of libarchive.
		\param client_data it is expected "Pointer of QtArchvieResource".
		\param buffer memory buffer is provided by this function. this memory buffer addres is same as QtArchiveResource::buffer. it is provided from client_data.
	 */
	extern "C" la_ssize_t qt_read_callback(struct archive *a, void *client_data, const void **buffer)
	{
		QtArchiveResource * qas = static_cast<QtArchiveResource*>(client_data);
		la_ssize_t result = 0;
		*buffer = nullptr;

		if (!qas->file.isOpen()) {
			result = -1;
			archive_set_error(a, EPERM, "File Not opened.");
		}
		else if (!qas->file.isReadable()) {
			result = -1;
			archive_set_error(a, EPERM, "File Not readable.");
		}
		else {
			result = qas->file.read(qas->buffer, qas->buffer_size);
			if (result < 0) {
				archive_set_error(a, EPERM, qas->file.errorString().toUtf8());
			}
			else {
				*buffer = qas->buffer;
			}
		}

		return result;
	}

	/*!
		\internal

		Provide operation for "skip data of file" to libarchive.
		Skip function is only provide positive skip. If you want to seek backward then you can use qt_seek_callback().

		\param a state structure of libarchive.
		\param client_data it is expected "Pointer of QtArchvieResource".
		\param request skip byte count. it permit only positive count.
	 */
	extern "C" la_int64_t qt_skip_callback(struct archive *a, void *client_data, la_int64_t request)
	{
		QtArchiveResource * qas = static_cast<QtArchiveResource*>(client_data);
		la_int64_t result = 0;

		if (request < 0) {
			result = -1;
			archive_set_error(a, EPERM, "Can't skip with nagative offset.");
		}
		else {
			result = qas->file.skip(request);
			if (result < 0) {
				archive_set_error(a, EPERM, qas->file.errorString().toUtf8());
			}
		}

		return result;
	}

	/*!
		\internal

		Provide operation for "seek position of file" to libarchive.

		\param a state structure of libarchive.
		\param client_data it is expected "Pointer of QtArchvieResource".
		\param offset seek byte from whence point. it accept negative bytes.
		\param whence this param 3 variation below.
				\li \c SEEK_SET : Seek from top of file.
				\li \c SEEK_CUR : Seek from current position.
				\li \c SEEK_END : Seek from end of file.
	 */
	extern "C" la_int64_t qt_seek_callback(struct archive *a, void *client_data, la_int64_t offset, int whence)
	{
		QtArchiveResource * qas = static_cast<QtArchiveResource*>(client_data);
		la_int64_t result = 0;

		qint64 size = qas->file.size();
		qint64 pos = qas->file.pos();
		qint64 target = 0;

		switch (whence) {
		case SEEK_SET:
			target = offset;
			break;
		case SEEK_CUR:
			target = pos + offset;
			break;
		case SEEK_END:
			target = size + offset;
			break;
		}

		if (target < 0) {
			target = 0;
		}
		else if (target > size) {
			target = size;
		}

		if (!qas->file.seek(target)) {
			archive_set_error(a, EPERM, "Can't seek file.");
			result = -1;
		}
		else {
			result = qas->file.pos();
		}

		return result;
	}

	/*!
		\internal

		Provide operation for "open file for write" to libarchive.

		\param a state structure of libarchive.
		\param client_data it is expected "Pointer of QtArchvieResource".
	 */
	extern "C" int qt_write_open_callback(struct archive *a, void *client_data)
	{
		QtArchiveResource * qas = static_cast<QtArchiveResource*>(client_data);
		int result = ARCHIVE_OK;

		if (!qas->file.open(QFile::WriteOnly | QFile::Truncate)) {
			result = ARCHIVE_FATAL;
			archive_set_error(a, EINVAL, qas->file.errorString().toUtf8());
		}
		return result;
	}

	/*!
		\internal

		Provide operation for "write data to file" to libarchive.

		\param a state structure of libarchive.
		\param client_data it is expected "Pointer of QtArchvieResource".
		\param buffer data is written to archive by this function.
		\param length data length that in buffer.
	 */
	extern "C"	la_ssize_t	qt_write_callback(struct archive *a, void *client_data, const void *buffer, size_t length)
	{
		QtArchiveResource * qas = static_cast<QtArchiveResource*>(client_data);
		la_ssize_t result = 0;

		if (!qas->file.isOpen()) {
			result = -1;
			archive_set_error(a, EPERM, "File Not opened.");
		}
		else if (!qas->file.isWritable()) {
			result = -1;
			archive_set_error(a, EPERM, "File Not writable.");
		}
		else {
			result = qas->file.write(static_cast<const char*>(buffer), length);
			if (result < 0) {
				archive_set_error(a, EPERM, qas->file.errorString().toUtf8());
			}
		}

		return result;
	}

	/*!
		\internal

		helper function for "open archive for extract data from archive" by libarchive.

		\param arInfo this function setup this param to "Read from archive file" by \a path information.
		\param path   target for read archive file.
	 */
	bool open_read_archive(QtArchiveInfo* arInfo, const QString& path, const QString& password = QString())
	{
		arInfo->ar = archive_read_new();
		archive_read_support_format_all(arInfo->ar);
		archive_read_support_compression_all(arInfo->ar);

		if (!password.isEmpty()) {
			archive_read_add_passphrase(arInfo->ar, password.toUtf8().constData());
		}

		archive_read_set_seek_callback(arInfo->ar, qt_seek_callback);

		arInfo->res.file.setFileName(path.toLocal8Bit());

		int r = archive_read_open2(arInfo->ar, &arInfo->res, qt_read_open_callback, qt_read_callback, qt_skip_callback, qt_close_callback);
		if (r != ARCHIVE_OK) {
			archive_read_close(arInfo->ar);
			archive_read_free(arInfo->ar);
			arInfo->ar = Q_NULLPTR;
			return false;
		}

		return true;
	}

	/*!
		\internal

		helper function for "close archive".
		if you open archive by open_read_archive() then you need call this function before destruct QtArchiveInfo. 

		\param arInfo read opened information structure.

	*/
	void close_read_archive(QtArchiveInfo* arInfo)
	{
		arInfo->entry = Q_NULLPTR;
		if (arInfo->ar != Q_NULLPTR) {
			archive_read_close(arInfo->ar);
			archive_read_free(arInfo->ar);
			arInfo->ar = Q_NULLPTR;
		}
	}

	/*!
		\internal

		helper function for "check archive format".
		this function need call after archive_read_next_header().
		because this function use result of archive_read_next_header().
		helper function read_next_entry() is same effect as archive_read_next_header().

		\param arInfo read opened information structure.
		*/
	TeArchive::ArchiveType check_format(QtArchiveInfo* arInfo) {
		TeArchive::ArchiveType type = TeArchive::AR_NONE;
		switch (archive_format(arInfo->ar) & ARCHIVE_FORMAT_BASE_MASK) {
		case ARCHIVE_FORMAT_TAR:
			switch (archive_compression(arInfo->ar)) {
			case ARCHIVE_COMPRESSION_NONE:
				type = TeArchive::AR_TAR;
				break;
			case ARCHIVE_COMPRESSION_GZIP:
				type = TeArchive::AR_TAR_GZIP;
				break;
			case ARCHIVE_COMPRESSION_BZIP2:
				type = TeArchive::AR_TAR_BZIP2;
				break;
			default:
				break;
			}
			break;
		case ARCHIVE_FORMAT_ZIP:
			type = TeArchive::AR_ZIP;
			break;
		case ARCHIVE_FORMAT_7ZIP:
			type = TeArchive::AR_7ZIP;
			break;
		case ARCHIVE_FORMAT_CPIO:
			type = TeArchive::AR_CPIO;
			break;
		case ARCHIVE_FORMAT_ISO9660:
			type = TeArchive::AR_ISO9660;
			break;
		case ARCHIVE_FORMAT_AR:
			type = TeArchive::AR_ARCHIVE;
			break;
		case ARCHIVE_FORMAT_CAB:
			type = TeArchive::AR_CAB;
			break;
		case ARCHIVE_FORMAT_RAR:
			type = TeArchive::AR_RAR;
			break;
		case ARCHIVE_FORMAT_LHA:
			type = TeArchive::AR_LHA;
			break;
		case ARCHIVE_FORMAT_SHAR:
			type = TeArchive::AR_SHAR;
			break;
		case ARCHIVE_FORMAT_WARC:
			type = TeArchive::AR_WARC;
			break;
		case ARCHIVE_FORMAT_MTREE:
			type = TeArchive::AR_MTREE;
			break;
		case ARCHIVE_FORMAT_RAW:
		case ARCHIVE_FORMAT_XAR:
		default:
			break;
		}
		return type;
	}

	/*!
		\internal

		helper function for "read next FileInfo that inner data of archive".
		you can call this function afer open_read_archive().

		\param arInfo read opened information structure.
		\param info file informaition of next archive entry.
	 */
	bool read_next_entry(QtArchiveInfo* arInfo, TeFileInfo* info) {
		info->type = TeFileInfo::EN_NONE;
		info->size = 0;
		info->path.clear();
		info->lastModified = QDateTime::currentDateTimeUtc();
		info->permissions = 0x644;

		while (ARCHIVE_OK == archive_read_next_header(arInfo->ar, &arInfo->entry)) {

			__LA_MODE_T mode = archive_entry_filetype(arInfo->entry);
			switch (mode) {
			case AE_IFREG:
				info->type = TeFileInfo::EN_FILE;
				break;
			case AE_IFDIR:
				info->type = TeFileInfo::EN_DIR;
				break;
			default:
				//reject other type.
				continue;
			}

			info->path = QDir::cleanPath(decode_entry_name(arInfo->entry));

			if (info->path.startsWith(".") || info->path.startsWith("/") || info->path.contains(":")) {
				//reject unacceptable path
				info->type = TeFileInfo::EN_NONE;
				info->path.clear();
				continue;
			}

			if (archive_entry_size_is_set(arInfo->entry)) {
				info->size = archive_entry_size(arInfo->entry);
			}

			if (archive_entry_mtime_is_set(arInfo->entry)) {
				time_t mtime = archive_entry_mtime(arInfo->entry);
				info->lastModified.setSecsSinceEpoch(mtime);
			}

			info->permissions = archive_entry_perm(arInfo->entry);
			return true;
		}
		return false;
	}

	/*!
		Return read bytes form archive by extraction.

		\return read bytes by 1 Kbyte (1024 byte) unit.
	*/
	inline int archive_read_bytes(QtArchiveInfo* arInfo)
	{
		la_int64_t read_bytes = archive_position_compressed(arInfo->ar);
		return read_bytes > 0 ? static_cast<int>( (read_bytes-1) / 1024 + 1) : 0;
	}
		
	/*!
		\internal

		helper function for "open archive file for create archive data" by libarchive

		\param arInfo this function setup this param to "Create archive file" by \a path information.
		\param path   path for creation.

	 */
	bool open_write_archvie(QtArchiveInfo* arInfo, const QString& path, TeArchive::ArchiveType type, const QString& password = QString())
	{
		arInfo->ar = archive_write_new();

		switch(type){
		case TeArchive::AR_ZIP:
			archive_write_set_format_zip(arInfo->ar);
			break;
		case TeArchive::AR_7ZIP:
			archive_write_set_format_7zip(arInfo->ar);
			archive_write_set_format_option(arInfo->ar, "7zip", "compression", "lzma2");
			break;
		case TeArchive::AR_TAR:
			archive_write_set_format_gnutar(arInfo->ar);
			break;
		case TeArchive::AR_TAR_GZIP:
			archive_write_set_format_gnutar(arInfo->ar);
			archive_write_set_compression_gzip(arInfo->ar);
			break;
		case TeArchive::AR_TAR_BZIP2:
			archive_write_set_format_gnutar(arInfo->ar);
			archive_write_set_compression_bzip2(arInfo->ar);
			break;
		default:
			archive_write_free(arInfo->ar);
			arInfo->ar = Q_NULLPTR;
			return false;
		}

		// Encrypted archive creation is currently supported for ZIP (AES-256).
		if (!password.isEmpty() && type == TeArchive::AR_ZIP) {
			archive_write_set_options(arInfo->ar, "zip:encryption=aes256");
			archive_write_set_passphrase(arInfo->ar, password.toUtf8().constData());
		}

		arInfo->res.file.setFileName(path.toLocal8Bit());

		int r = archive_write_open(arInfo->ar, &arInfo->res, qt_write_open_callback, qt_write_callback, qt_close_callback);
		if (r != ARCHIVE_OK) {
			archive_write_close(arInfo->ar);
			archive_write_free(arInfo->ar);
			arInfo->ar = Q_NULLPTR;
			return false;
		}

		return true;
	}

	/*!
		\internal

		helper function for "close archive".
		if you open archive by open_write_archive() then you need call this function before destruct QtArchiveInfo.

		\param arInfo write opened information structure.
	 */
	void close_write_archive(QtArchiveInfo* arInfo)
	{
		arInfo->entry = Q_NULLPTR;
		if (arInfo->ar != Q_NULLPTR) {
			archive_write_close(arInfo->ar);
			archive_write_free(arInfo->ar);
			arInfo->ar = Q_NULLPTR;
		}
	}
}

namespace TeArchive {

/*!
	\class TeArchive::Reader
	\ingroup utility
	\brief Helper class for extract data from archvie.
	
	This is helper class for extract data from archive used by libarchive.
	This class currentry support .zip .7z .tar .tar.gz .tar.bz files.
	And and also potentialy support to formats that is supported by libarchive.

	This class auto detect format type of archvie. so you don't need set format type to this class.

	A simple usage is below.
	\code
		TeArchive::Reader reader;
		reader.open("archvie_file");
		reader.extractAll("destination_path");
		reader.close();
	\endcode
 */


Reader::Reader()
{
}

/*!
	Constructor of archive reader.
	it open \a path after construct.
 */
Reader::Reader(const QString & path)
{
	open(path);
}


Reader::~Reader()
{
	close();
}

/*!
	Set callback function that use for confirm "overwrite" when extracted file is already exist.

	Parameter of callback function is QFileInfo of extraction file. If callback function return true
	then this file is overwrite by extracted data. If callback function return false then
	Reader skip exctract relative data.
	If you want to change extract path. You can use QFileInfo::setFile() with return true.
 */
void Reader::setCallback( bool(*overwrite)(QFileInfo*) )
{
	overwrite_check = overwrite;
}

/*!
	Set the password used to open and extract an encrypted archive.
 */
void Reader::setPassword(const QString& password)
{
	m_password = password;
}

/*!
	Open archive file.
	If archive file is not found or Reader can't detect format of archive then this function failed and return false.
	This function close file, that already opened by this function, before open another file.
 */
bool Reader::open(const QString & path)
{
	bool result = false;
	close();
	if (!QFile::exists(path)) {
		m_result = RESULT_FATAL;
		return false;
	}

	QtArchiveInfo arInfo;

	if (!open_read_archive(&arInfo, path, m_password)) {
		m_result = RESULT_FATAL;
		return false;
	}

	int r = archive_read_next_header(arInfo.ar, &arInfo.entry);
	if (r == ARCHIVE_OK || r == ARCHIVE_WARN) {
		m_type = check_format(&arInfo);
		if (m_type != AR_NONE) {
			result = true;
			m_path = path;
			m_encrypted = (archive_read_has_encrypted_entries(arInfo.ar) > 0);
			m_result = RESULT_OK;
		}
		else {
			m_result = RESULT_FORMAT_ERROR;
		}
	}
	else {
		// The first header could not be read.  For header-encrypted archives
		// (e.g. 7-Zip) this indicates a missing or incorrect passphrase.
		const char* es = archive_error_string(arInfo.ar);
		QString err = (es != nullptr) ? QString::fromLocal8Bit(es) : QString();
		if (err.contains("passphrase", Qt::CaseInsensitive)
			|| err.contains("password", Qt::CaseInsensitive)
			|| err.contains("encrypt", Qt::CaseInsensitive)) {
			m_encrypted = true;
			m_result = m_password.isEmpty() ? RESULT_PASSWORD_REQUIRED : RESULT_WRONG_PASSWORD;
		}
		else {
			m_result = RESULT_FATAL;
		}
		if (!err.isEmpty()) {
			emit error(err);
		}
	}

	close_read_archive(&arInfo);

	return result;
}

/*!
	Validate the currently held password against the opened archive.
 */
Reader::Result Reader::verifyPassword()
{
	if (m_path.isEmpty()) {
		m_result = RESULT_FATAL;
		return m_result;
	}

	QtArchiveInfo arInfo;
	if (!open_read_archive(&arInfo, m_path, m_password)) {
		m_result = RESULT_FATAL;
		return m_result;
	}

	Result res = RESULT_OK;
	for (;;) {
		int r = archive_read_next_header(arInfo.ar, &arInfo.entry);
		if (r == ARCHIVE_EOF) {
			break;
		}
		if (r < ARCHIVE_WARN) {
			// Header decryption failed (header-encrypted archive).
			res = m_password.isEmpty() ? RESULT_PASSWORD_REQUIRED : RESULT_WRONG_PASSWORD;
			break;
		}
		if (archive_entry_is_encrypted(arInfo.entry)
			&& archive_entry_filetype(arInfo.entry) == AE_IFREG) {
			const void* buff;
			size_t size = 0;
			la_int64_t offset = 0;
			int dr = archive_read_data_block(arInfo.ar, &buff, &size, &offset);
			if (dr < ARCHIVE_OK && dr != ARCHIVE_EOF) {
				res = m_password.isEmpty() ? RESULT_PASSWORD_REQUIRED : RESULT_WRONG_PASSWORD;
			}
			break; // a single encrypted entry is enough to validate the password.
		}
	}

	close_read_archive(&arInfo);
	m_result = res;
	return res;
}

/*!
	close archive file if it is already opened.
 */
void Reader::close()
{
	m_type = AR_NONE;
	m_encrypted = false;
	m_path.clear();
}

void Reader::cancel()
{
	m_cancel = true;
}

void Reader::clearCancel()
{
	m_cancel = false;
}

/*!
	Extract all of data in archive to \a destPath.

	\param destPath destination path.
	Entries that fail to extract are skipped and the remaining entries are still processed.

	\param destPath destination path.
	\return false on cancellation or if any entry failed to extract.
 */
bool Reader::extractAll(const QString & destPath)
{
	return extractAllResult(destPath) == OperationResult::Succeeded;
}

OperationResult Reader::extractAllResult(const QString& destPath)
{
	TeFileInfo info;

	if (m_path.isEmpty()) {
		emit finished();
		return OperationResult::Failed;
	}
	
	QtArchiveInfo arInfo;

	QFileInfo srcInfo(m_path);
	if (!srcInfo.isReadable()) {
		emit finished();
		return OperationResult::Failed;
	}

	emit maximumValue(static_cast<int>( (srcInfo.size()-1)/1024+1));

	if (m_cancel) {
		emit finished();
		return OperationResult::Cancelled;
	}

	if (!open_read_archive(&arInfo, m_path, m_password)) {
		emit finished();
		return OperationResult::Failed;
	}

	QString destBase;
	if (destPath.endsWith('/')) {
		destBase = destPath;
	}
	else {
		destBase = destPath + "/";
	}

	QDir dir;
	bool failed = false;
	while (!m_cancel && read_next_entry(&arInfo, &info)) {
		emit currentFileInfoChanged(info);
		emit valueChanged(archive_read_bytes(&arInfo));
		if (m_cancel) break;

		if (info.type == TeFileInfo::EN_DIR) {
			if (!dir.mkpath(destBase + info.path))
				failed = true;
		}
		else if (info.type == TeFileInfo::EN_FILE) {
			QFileInfo fileInfo(destBase + info.path);
			if (fileInfo.exists()) {
				if ((overwrite_check != Q_NULLPTR) && !overwrite_check(&fileInfo)) {
					continue;
				}
				if (m_cancel) break;
			}

			if (!dir.exists(fileInfo.path()) && !dir.mkpath(fileInfo.path())) {
				failed = true;
				continue;
			}

			QFile ofile(fileInfo.filePath());
			if (!ofile.open(QFile::WriteOnly | QFile::Truncate)) {
				failed = true;
				continue;
			}

			const bool copied = copy_data(&arInfo, &ofile);

			ofile.close();
			if (m_cancel) {
				ofile.remove();
			}
			else if (!copied) {
				failed = true;
			}
		}
	}

	close_read_archive(&arInfo);

	// Completion slots can reset or cancel the progress dialog; the work is already done.
	const auto result = m_cancel ? OperationResult::Cancelled
		: (failed ? OperationResult::Failed : OperationResult::Succeeded);
	emit finished();
	return result;
}

/*!
	Extract selected data of archive to \a destPath.
	\a base is target path in archive. \a entries is list of file or directories path in archive
	that is relative from \a base.
	If you set directory in entries then thats children are also selected. 

	\param destPath destination path.
	\param base     base path in archive. all of \a entries are relative to this path.
	\param entries  extraction files list.
 */
bool Reader::extract(const QString & destPath, const QString & base, const QStringList & entries)
{
	TeFileInfo info;

	if (m_path.isEmpty()) {
		emit finished();
		return false;
	}

	QFileInfo srcInfo(m_path);
	if (!srcInfo.isReadable()) {
		emit finished();
		return false;
	}

	QString basePath;
	if (base.isEmpty()) {
		basePath = "";
	}
	else {
		basePath = QDir::cleanPath(base) + "/";
	}


	emit maximumValue(static_cast<int>((srcInfo.size() - 1) / 1024 + 1));

	QtArchiveInfo arInfo;
	if (!open_read_archive(&arInfo, m_path, m_password)) {
		emit finished();
		return false;
	}

	QString destBase;
	if (destPath.endsWith('/')) {
		destBase = destPath;
	}
	else {
		destBase = destPath + "/";
	}

	QDir dir;
	while (read_next_entry(&arInfo, &info)) {
		if (m_cancel) break;

		emit currentFileInfoChanged(info);
		emit valueChanged(archive_read_bytes(&arInfo));

		if (info.type == TeFileInfo::EN_DIR || info.type == TeFileInfo::EN_FILE) {
			if (!info.path.startsWith(basePath)) {
				continue;
			}
			bool found = false;
			for (auto&& entry : entries) {
				if (info.path.mid(basePath.length()).startsWith(entry)) {
					if(info.path.length() == basePath.length() + entry.length() ){
						//match file or directory. so this entry is target. so extract this entry.
						found = true; break;
					}else{
						if (info.path.at(basePath.length() + entry.length()) == '/') {
							//match directory part. so this entry is child of directory. so extract this entry.
							found = true; break;
						}
					}
				}
			}
			if (!found) continue;
		}

		if (info.type == TeFileInfo::EN_DIR) {
			dir.mkpath(destBase + info.path);
		}
		else if (info.type == TeFileInfo::EN_FILE) {
			QFileInfo fileInfo(destBase + info.path.mid(basePath.length()));
			if (fileInfo.exists() && (overwrite_check != Q_NULLPTR) && !overwrite_check(&fileInfo)) {
				continue;
			}

			if (!dir.exists(fileInfo.path())) {
				dir.mkpath(fileInfo.path());
			}

			QFile ofile(fileInfo.filePath());
			if (!ofile.open(QFile::WriteOnly | QFile::Truncate)) {
				continue;
			}

			copy_data(&arInfo, &ofile);

			ofile.close();
			if (m_cancel) {
				ofile.remove();
			}
		}
	}

	close_read_archive(&arInfo);

	emit finished();
	return true;
}

/*!
	helper function for "copy data that in archive to file".
	this function copy current entry data to file. so before call this function.
	you need set target entry by read_next_entry().

	\param arPtr  Pointer of QtArchiveInfo. QtArchiveInfo is not defined outside of this file, so we use void pointer.
	\param ofile  Extract current archvie entry to this file.
 */
bool Reader::copy_data(void* arPtr, QFile* ofile)
{
	int r;
	const void* buff;
	size_t size = 0;
	la_int64_t offset = 0;

	QtArchiveInfo* arInfo = static_cast<QtArchiveInfo*>(arPtr);

	for (;;) {
		if (m_cancel) break;

		r = archive_read_data_block(arInfo->ar, &buff, &size, &offset);
		if (r == ARCHIVE_EOF)
			return true;
		if (r != ARCHIVE_OK)
			return false;

		qint64 wsize = ofile->write(static_cast<const char*>(buff), size);
		if (wsize < 0 || wsize < static_cast<qint64>(size)) {
			return false;
		}
		
		emit valueChanged(archive_read_bytes(arInfo));
	}
	return false;
}

bool Reader::isValid() const
{
	return m_type != AR_NONE;
}

/*!
	Return the type of archive format.
 */
ArchiveType Reader::type() const
{
	return m_type;
}

/*!
	Return the iterator. It use for check entry in archive and point to begin of archvie entry.
 */
Reader::const_iterator Reader::begin()
{
	return const_iterator(this);
}

/*!
	Return the iterator. It point to end of archive entry.
 */
Reader::const_iterator Reader::end()
{
	return const_iterator();
}

/*!
	constructor of iterator that use for check entry in archive.
	\a ar is target class for information.
 */
Reader::const_iterator::const_iterator(Reader * ar)
{
	data = nullptr;
	if (!ar->m_path.isEmpty()) {
		QtArchiveInfo* arInfo = new QtArchiveInfo;
		data = arInfo;

		open_read_archive(arInfo, ar->m_path, ar->m_password);
		if (!read_next_entry(arInfo, &info)) {
			close_read_archive(arInfo);
			delete arInfo;
			data = Q_NULLPTR;
		}
	}
}

/*!
	copy constructor of iterator that use for check entry in archive.
	it copy from \a o.
 */
Reader::const_iterator::const_iterator(const_iterator && o) noexcept
{
	data = o.data;
	info = std::move(o.info);

	o.data = Q_NULLPTR;
}

Reader::const_iterator::~const_iterator()
{
	if (data != Q_NULLPTR) {
		QtArchiveInfo* arInfo = static_cast<QtArchiveInfo*>(data);
		close_read_archive(arInfo);
		delete arInfo;
		
		data = Q_NULLPTR;
	}
}

Reader::const_iterator& Reader::const_iterator::operator++()
{
	if (data != Q_NULLPTR) {
		QtArchiveInfo* arInfo = static_cast<QtArchiveInfo*>(data);
		if (!read_next_entry(arInfo, &info)) {
			close_read_archive(arInfo);
			delete arInfo;
			data = Q_NULLPTR;
		}
	}
	return *this;
}

/*!
	\class TeArchive::Writer
	\ingroup utility
	\brief Helper class for create archvie from files.

	This is helper class for create archive from files used by libarchive.
	This class currentry support .zip .7z .tar .tar.gz .tar.bz files.
	And and also potentialy support to formats that is supported by libarchive.

	A simple usage for zip file is below.
	\code
		TeArchive::Writer writer;
		writer.addEntry("path_of_files","");
		writer.archive("name_of_archive_file",TeArchvie::AR_ZIP);
	\endcode
 */
Writer::Writer()
{
}


Writer::~Writer()
{
}

/*!
	Clear entries.
 */
void Writer::clear()
{
	m_totalBytes = 0;
	m_cancel = false;
	m_entryList.clear();
}

/*!
	Set the password used to encrypt the created archive (ZIP / AES-256).
 */
void Writer::setPassword(const QString& password)
{
	m_password = password;
}

/*!
	Count of entries. usually this function return different count to number of call addEntry() and count of entries in addEntries().
	Because this count is include children of directory.
 */
int Writer::count()
{
	return m_entryList.size();
}

void Writer::cancel()
{
	m_cancel = true;
}

void Writer::clearCancel()
{
	m_cancel = false;
}

/*!
	Add file or directory to \a dest path in archive.

	\param src  target file. it include archive file after call archive().
	\param dest destination path in archive file. it is file path of \a src in archive.
 */
bool Writer::addEntry(const QString & src, const QString& dest)
{
	ArchiveInfo info;
	info.dst = QDir::cleanPath(dest);
	if(info.dst.startsWith('/') || info.dst.startsWith('.') || m_entryList.contains(info))
		return false;

	QFileInfo fileInfo(src);
	if (!fileInfo.exists())
		return false;

	info.src = QDir::cleanPath(src);

	if (fileInfo.isDir() && !fileInfo.isSymLink()) {
		info.type = TeFileInfo::EN_DIR;
		QDir dir(info.src);
		QStringList entries = dir.entryList(QDir::Dirs | QDir::Files|QDir::NoDotAndDotDot|QDir::System|QDir::Hidden);
		if (!entries.isEmpty()) {
			return addEntries(info.src, entries, dest);
		}
		else {
			m_entryList.append(info);
		}
	}
	else if (fileInfo.isFile()) {
		info.type = TeFileInfo::EN_FILE;
		info.size = fileInfo.size();
		m_entryList.append(info);
		m_totalBytes += info.size;
	}
	else {
		return false;
	}

	TeFileInfo tInfo;
	tInfo.type = info.type;
	tInfo.size = info.size;
	tInfo.path = info.dst;
	tInfo.lastModified = fileInfo.lastModified();
	tInfo.permissions = fileInfo.permissions();
	
	emit addedFileInfo(tInfo);

	return true;
}

/*!
	Add multi files or directories to \a dest that is path in archive.
	\a base is base path of srcList. and srcList point to target files or directories by relative to \a base.

	\param base base path of \a srcList.
	\param target file pathes. it is relative path from \a base.
	\param dest destination directory path in archive. all of \a srcList path add to under this entry.
 */
bool Writer::addEntries(const QString & base, const QStringList & srcList, const QString & dest)
{
	bool result = false;
	QString basePath,destPath;
	if (base.isEmpty() || base.endsWith('/')) {
		basePath = base;
	}
	else {
		basePath = base + "/";
	}
	if (dest.isEmpty() || dest.endsWith('/')) {
		destPath = dest;
	}
	else {
		destPath = dest + "/";
	}

	for (const auto& src : srcList) {
		if (addEntry(basePath + src, destPath + src)) {
			result = true;
		}
	}

	return result;
}

/*!
	Create archive file by added entries.
	You can select archive format by \a type parameter.

	\param archive file pathl. this function create archive with this file path.
	\param type archive type.
 */
bool Writer::archive(const QString & dest, ArchiveType type)
{
	return archiveResult(dest, type) == OperationResult::Succeeded;
}

OperationResult Writer::archiveResult(const QString& dest, ArchiveType type)
{
	emit maximumValue((m_totalBytes - 1) / 1024 + 1);

	if (m_cancel) {
		emit finished();
		return OperationResult::Cancelled;
	}

	QtArchiveInfo arInfo;
	if (!open_write_archvie(&arInfo, dest, type, m_password)) {
		emit finished();
		return OperationResult::Failed;
	}

	qint64 total = 0;
	archive_entry* entry;

	for (const auto& info : m_entryList) {
		if (m_cancel) break;

		QFileInfo fileInfo(info.src);
		if (!fileInfo.isFile() && !fileInfo.isDir()) continue;

		TeFileInfo tInfo;
		tInfo.type = info.type;
		tInfo.path = info.dst;
		tInfo.size = info.size;
		tInfo.lastModified = fileInfo.lastModified();
		tInfo.permissions = fileInfo.permissions();

		emit currentFileInfoChanged(tInfo);
		if (m_cancel) break;

		entry = archive_entry_new();
		archive_entry_set_pathname(entry, info.dst.toLocal8Bit());
		if (fileInfo.isDir()) {
			archive_entry_set_filetype(entry, AE_IFDIR);
		}
		else if (fileInfo.isFile()) {
			archive_entry_set_filetype(entry, AE_IFREG);
			archive_entry_set_perm(entry, 0644);
			archive_entry_set_size(entry, fileInfo.size());
			archive_entry_set_birthtime(entry, fileInfo.birthTime().toSecsSinceEpoch(), 0);
			archive_entry_set_mtime(entry, fileInfo.lastModified().toSecsSinceEpoch(), 0);
		}
		
		archive_write_header(arInfo.ar, entry);

		if (fileInfo.isFile() && fileInfo.size() > 0) {
			QFile file(info.src);
			if (file.open(QFile::ReadOnly)) {
				qint64 length = 0;
				while (!m_cancel && (length = file.read(arInfo.res.buffer, arInfo.res.buffer_size)) > 0) {
					archive_write_data(arInfo.ar, arInfo.res.buffer, length);
					total += length;
					emit valueChanged((total-1)/1024+1);
				}
			}
			file.close();
		}

		archive_entry_free(entry);
	}

	close_write_archive(&arInfo);
	if (m_cancel) {
		QFile::remove(dest);
		return OperationResult::Cancelled;
	}

	emit finished();
	return OperationResult::Succeeded;
}

}
