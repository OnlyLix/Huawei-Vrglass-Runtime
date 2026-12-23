// host_camtap.h - taps the vendor SLAM camera frames (passthrough source).
#pragma once

#include <windows.h>

//! Inline hook on VR6DOF!CCameraDS::SampleGrabberCallback::BufferCB. Every
//! YUY2 frame the vendor hands to its own callback is copied into the shared
//! memory ring "Local\\HuaweiXR_Camera" for the runtime compositor.
void host_cam_tap_install(void);

//! C entry called from the generated stub. buf = vendor frame buffer,
//! len = buffer length in bytes, t = sample time (seconds).
extern "C" void host_cam_tap_frame(const void *buf, unsigned len, double t);