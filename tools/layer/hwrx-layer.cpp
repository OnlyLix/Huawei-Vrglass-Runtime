// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
// hwrx-layer.exe entry point; all logic lives in hwrx_layer.cpp so the control
// centre links the same core.
#include "hwrx_layer.h"

int
wmain(int argc, wchar_t **argv)
{
	return hwrx_layer_main(argc, argv);
}