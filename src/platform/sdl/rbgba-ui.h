/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef RBGBA_UI_H
#define RBGBA_UI_H

#include <mgba-util/common.h>

CXX_GUARD_START

struct mArguments;
struct mGraphicsOpts;

int rbgbaRunUI(struct mArguments* initialArgs, struct mGraphicsOpts* initialGraphicsOpts);

CXX_GUARD_END

#endif
