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

#include "TeCmdArchive.h"
#include "TeViewStore.h"
#include "utils/TeUtils.h"
#include "widgets/TeFileFolderView.h"
#include "widgets/TeArchiveFolderView.h"
#include "utils/TeArchive.h"

#include <QFileInfo>
#include <QMessageBox>
#include <QFileDialog>
#include <QProgressDialog>

/**
 * @file TeCmdArchive.cpp
 * @brief Implementation of TeCmdArchive.
 * @ingroup commands
 */

TeCmdArchive::TeCmdArchive()
{
}


TeCmdArchive::~TeCmdArchive()
{
}

bool TeCmdArchive::isSelected(TeViewStore* p_store, const TeCmdParam* p_cmdParam)
{
	NOT_USED(p_store);
	NOT_USED(p_cmdParam);
	return false;
}

QFlags<TeTypes::CmdType> TeCmdArchive::type()
{
	return QFlags<TeTypes::CmdType>(
		TeTypes::CMD_TRIGGER_NORMAL
		// TeTypes::CMD_TRIGGER_SELECT

		| TeTypes::CMD_CATEGORY_TREE
		| TeTypes::CMD_CATEGORY_LIST
		| TeTypes::CMD_CATEGORY_OTHER

		| TeTypes::CMD_TARGET_FILE
		| TeTypes::CMD_TARGET_DIRECTORY
	);
}

/**
* Copy selected files to target directory
*/
bool TeCmdArchive::execute(TeViewStore* p_store)
{
	TeArchiveFolderView* p_arc = qobject_cast<TeArchiveFolderView*>(p_store->currentFolderView());

	if (p_arc != nullptr) {
		// In a writable archive view, the Archive command commits the staged
		// entries to the target archive file. Read-only mounts have nothing to commit.
		if (p_arc->isReadOnly()) {
			return true;
		}

		QString targetPath = p_arc->archivePath();
		if (targetPath.isEmpty()) {
			targetPath = QFileDialog::getSaveFileName(p_store->mainWindow(), QObject::tr("Archive file path"), QString(), QObject::tr("Archive (*.zip *.tgz *.tar.gz *.tar.bz2 *.7z)"));
		}
		if (targetPath.isEmpty()) {
			return true;
		}

		TeArchive::ArchiveType type = archiveTypeFromPath(targetPath);
		if (type == TeArchive::AR_NONE) {
			QMessageBox msg(p_store->mainWindow());
			msg.setIconPixmap(QIcon(":TableEngine/warning.png").pixmap(32, 32));
			msg.setText(QObject::tr("Unsupported archive type.") + QString("\n") + targetPath);
			msg.exec();
			return true;
		}

		if (p_arc->commitResult(targetPath, type) == TeArchive::OperationResult::Failed) {
			QMessageBox msg(p_store->mainWindow());
			msg.setIconPixmap(QIcon(":TableEngine/warning.png").pixmap(32, 32));
			msg.setText(QObject::tr("Failed to create the following archive file.") + QString("\n") + targetPath);
			msg.exec();
		}
		return true;
	}

	TeFileFolderView* p_folder = qobject_cast<TeFileFolderView*>(p_store->currentFolderView());

	if (p_folder != nullptr) {

		QStringList paths;

		if (getSelectedItemList(p_store, &paths)) {
			//get distination folder.
			QString targetPath = QFileDialog::getSaveFileName(p_store->mainWindow(), QObject::tr("Archive file path"), p_folder->currentPath(), QObject::tr("Archive (*.zip *.tgz *.tar.gz *.tar.bz2 *.7z)"));
			if (targetPath.isEmpty()) {
				//Too match message

				//QMessageBox msg(p_store->mainWindow());
				//msg.setIconPixmap(QIcon(":TableEngine/warning.png").pixmap(32, 32));
				//msg.setText(QObject::tr("Failed Archive Function.\nArchive file path is not set."));
				//msg.exec();
			}
			else {
				archiveItems(p_store,paths, targetPath,p_folder->currentPath());
			}
		}
	}

	return true;
}

TeArchive::ArchiveType TeCmdArchive::archiveTypeFromPath(const QString& targetPath)
{
	QFileInfo targetInfo(targetPath);
	const QString suffix = targetInfo.completeSuffix();

	if (suffix == "zip") {
		return TeArchive::AR_ZIP;
	}
	else if (suffix == "tgz") {
		return TeArchive::AR_TAR_GZIP;
	}
	else if (suffix == "tar.gz") {
		return TeArchive::AR_TAR_GZIP;
	}
	else if (suffix == "tar.bz2") {
		return TeArchive::AR_TAR_BZIP2;
	}
	else if (suffix == "7z") {
		return TeArchive::AR_7ZIP;
	}
	return TeArchive::AR_NONE;
}

void TeCmdArchive::archiveItems(TeViewStore* p_store, const QStringList & list, const QString & targetPath, const QString& currentPath)
{
	bool bSuccess = true;
	QFileInfo info(targetPath);

	TeArchive::ArchiveType type = TeArchive::AR_NONE;
	QFileInfo targetInfo(targetPath);
	if (targetInfo.completeSuffix() == "zip") {
		type = TeArchive::AR_ZIP;
	}
	else if (targetInfo.completeSuffix() == "tgz") {
		type = TeArchive::AR_TAR_GZIP;
	}
	else if (targetInfo.completeSuffix() == "tar.gz") {
		type = TeArchive::AR_TAR_GZIP;
	}
	else if (targetInfo.completeSuffix() == "tar.bz2") {
		type = TeArchive::AR_TAR_BZIP2;
	}
	else if (targetInfo.completeSuffix() == "7z") {
		type = TeArchive::AR_7ZIP;
	}

	if (type == TeArchive::AR_NONE) {
		QMessageBox msg(p_store->mainWindow());
		msg.setIconPixmap(QIcon(":TableEngine/warning.png").pixmap(32, 32));
		msg.setText(QObject::tr("Unsupported archive type.") + QString("\n") + targetPath);
		msg.exec();
		bSuccess = false;
	}

	if (bSuccess) {
		TeArchive::Writer writer;
		QString currentPathWithSlash = currentPath.isEmpty() ? "" : currentPath + "/";

		QProgressDialog progress(QObject::tr(""), QObject::tr("Cancel"), 0, list.size(), p_store->mainWindow());
		progress.setWindowTitle(QObject::tr("Archive"));
/*
		QObject::connect(&writer, &TeArchive::Writer::addedFileInfo, [&progress,&writer](const TeArchive::FileInfo& info){
				progress.setLabelText(QObject::tr("Add : ") + info.path.right(30));
			});
*/
		progress.setWindowModality(Qt::WindowModal);

		progress.setMaximum(list.size());
		for (const auto& path: list) {
			if (path.startsWith(currentPathWithSlash)) {
				bSuccess &= writer.addEntry(path, path.sliced(currentPathWithSlash.size()));
			}
			else {
				bSuccess = false;
				break;
			}
		}
		if (bSuccess) {
			QObject::connect(&writer, &TeArchive::Writer::maximumValue, &progress, &QProgressDialog::setMaximum);
			QObject::connect(&writer, &TeArchive::Writer::valueChanged, &progress, &QProgressDialog::setValue);
			QObject::connect(&writer, &TeArchive::Writer::currentFileInfoChanged, [&progress](const TeFileInfo& info) {
					progress.setLabelText(QObject::tr("Archive : ") + info.path.right(30));
				});
			QObject::connect(&writer, &TeArchive::Writer::finished, [&progress]() { progress.setValue(progress.maximum()); });
			QObject::connect(&progress, &QProgressDialog::canceled, &writer, &TeArchive::Writer::cancel);

			const auto result = writer.archiveResult(targetPath, type);
			if (result == TeArchive::OperationResult::Cancelled)
				return;
			bSuccess = result == TeArchive::OperationResult::Succeeded;
		}
	}

	if (!bSuccess) {
		QMessageBox msg(p_store->mainWindow());
		msg.setIconPixmap(QIcon(":TableEngine/warning.png").pixmap(32, 32));
		msg.setText(QObject::tr("Failed to create the following archive file.") + QString("\n") + targetPath);
		msg.exec();
	}
}
