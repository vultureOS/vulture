/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "Reporter.h"

namespace ReportCrash {

// "NAME quit unexpectedly.": the application's icon, what happened, and what can be done about it: Ignore, Report…
// (the report, in Console) and Reopen. In the wide form of a Mac's older alerts, as its Problem Reporter still has.
void show_crash_window(Written);

}
