#pragma once

#include <QMetaType>

enum class TeFileOperationResult {
	Succeeded,
	Failed,
	Cancelled
};

Q_DECLARE_METATYPE(TeFileOperationResult)
