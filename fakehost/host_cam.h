// host_cam.h - camera channel probe module of posehost (P5-3 / P1-4).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "openvr_driver.h"

//! Minimal description of a tracked device, so the camera probe does not depend
//! on the host's internal device table.
struct HostCamDev
{
	int cls; //!< vr::ETrackedDeviceClass
	std::string serial;
	uint32_t index;
	vr::ITrackedDeviceServerDriver *drv;
};

//! Provided by host.cpp: writes one line to fakehost.log.
void
host_cam_logf(const char *fmt, ...);

//! Provided by host_cam.cpp: log a line to fakehost.log and cam_probe.log.
void
host_cam_note(const char *msg);

//! Probe every HMD in \p devs for IVRCameraComponent and drain a few frames.
void
host_cam_probe(const std::vector<HostCamDev> &devs);