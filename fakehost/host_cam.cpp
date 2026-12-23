// host_cam.cpp - camera channel probe of posehost (P5-3 / P1-4).
//
// Asks the HMD for its IVRCameraComponent_003 (the same interface SteamVR uses
// for the chaperone camera / passthrough) and drains a few frames to disk.
// Enabled with HUAWEI_CAM_PROBE=1 or the camprobe.flag marker so normal pose
// serving is unaffected.
#include <windows.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "host_cam.h"

// Path of a probe artefact next to this exe (runtime folder), never the dev tree.
static void
cam_out_path(const char *leaf, char *out, size_t cap)
{
	char exe[MAX_PATH] = {0};
	char *slash;
	if (GetModuleFileNameA(NULL, exe, MAX_PATH) != 0 && (slash = strrchr(exe, '\\')) != NULL) {
		slash[1] = 0;
		snprintf(out, cap, "%s%s", exe, leaf);
	} else {
		snprintf(out, cap, "%s", leaf);
	}
}

static void
camlog(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	char buf[1024];
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	host_cam_logf("%s", buf);
	char lp[MAX_PATH + 32];
	cam_out_path("cam_probe.log", lp, sizeof(lp));
	FILE *f = fopen(lp, "a");
	if (f) {
		fprintf(f, "%s\n", buf);
		fclose(f);
	}
}

void
host_cam_note(const char *msg)
{
	camlog("%s", msg);
}

static void
cam_write_bmp(const char *path, const unsigned char *mono, int w, int h)
{
	int rowsz = (w * 3 + 3) & ~3;
	int imgsz = rowsz * h;
	BITMAPFILEHEADER fh;
	BITMAPINFOHEADER ih;
	memset(&fh, 0, sizeof(fh));
	memset(&ih, 0, sizeof(ih));
	fh.bfType = 0x4D42;
	fh.bfOffBits = (DWORD)(sizeof(fh) + sizeof(ih));
	fh.bfSize = fh.bfOffBits + imgsz;
	ih.biSize = sizeof(ih);
	ih.biWidth = w;
	ih.biHeight = h;
	ih.biPlanes = 1;
	ih.biBitCount = 24;
	ih.biCompression = BI_RGB;
	ih.biSizeImage = imgsz;
	FILE *f = fopen(path, "wb");
	if (!f) {
		camlog("CAM bmp open failed %s", path);
		return;
	}
	fwrite(&fh, 1, sizeof(fh), f);
	fwrite(&ih, 1, sizeof(ih), f);
	std::vector<unsigned char> line(rowsz, 0);
	for (int y = h - 1; y >= 0; --y) {
		const unsigned char *s = mono + (size_t)y * w;
		for (int x = 0; x < w; ++x) {
			line[x * 3 + 0] = s[x];
			line[x * 3 + 1] = s[x];
			line[x * 3 + 2] = s[x];
		}
		fwrite(line.data(), 1, rowsz, f);
	}
	fclose(f);
	camlog("CAM wrote %s (%dx%d)", path, w, h);
}

void
host_cam_probe(const std::vector<HostCamDev> &devs)
{
	for (const auto &d : devs) {
		if (d.cls != vr::TrackedDeviceClass_HMD)
			continue;
		camlog("CAM probing HMD serial=%s idx=%u", d.serial.c_str(), d.index);
		void *raw = d.drv->GetComponent(vr::IVRCameraComponent_Version);
		camlog("CAM GetComponent(\"%s\") -> %p", vr::IVRCameraComponent_Version, raw);
		const char *cands[] = {"IVRCameraComponent_004", "IVRCameraComponent_002",
		                       "IVRCameraComponent_001", "ITrackedCamera_001"};
		for (int ci = 0; ci < 4 && !raw; ci++) {
			raw = d.drv->GetComponent(cands[ci]);
			camlog("CAM GetComponent(\"%s\") -> %p", cands[ci], raw);
		}
		if (!raw) {
			camlog("CAM this HMD exposes no camera component");
			continue;
		}
		vr::IVRCameraComponent *cam = (vr::IVRCameraComponent *)raw;
		camlog("CAM current stream format = %d", (int)cam->GetCameraVideoStreamFormat());

		int chosen = -1;
		uint32_t fw = 0, fh_ = 0;
		for (int f = vr::CVS_FORMAT_RAW10; f < vr::CVS_MAX_FORMATS; f++) {
			uint32_t w = 0, h = 0;
			bool ok = cam->GetCameraFrameDimensions((vr::ECameraVideoStreamFormat)f, &w, &h);
			camlog("CAM fmt %d dims ok=%d %ux%u", f, (int)ok, w, h);
			if (ok && w && h && chosen < 0) {
				chosen = f;
				fw = w;
				fh_ = h;
			}
		}
		if (chosen < 0) {
			camlog("CAM no format reports dimensions, keeping current");
			chosen = (int)cam->GetCameraVideoStreamFormat();
		}

		int qsz = 0;
		uint32_t need = 0;
		bool okb = cam->GetCameraFrameBufferingRequirements(&qsz, &need);
		camlog("CAM buffering req ok=%d queue=%d bytes=%u", (int)okb, qsz, need);
		if (qsz < 1)
			qsz = 1;
		if (qsz > 4)
			qsz = 4;
		if (!need)
			need = fw * fh_ * 2;
		if (!need)
			need = 1920 * 1080 * 3;
		camlog("CAM using fmt %d %ux%u, %d buffers of %u bytes", chosen, fw, fh_, qsz, need);

		std::vector<std::vector<unsigned char>> bufs(qsz);
		std::vector<void *> ptrs(qsz);
		for (int i = 0; i < qsz; i++) {
			bufs[i].assign(need, 0);
			ptrs[i] = bufs[i].data();
		}
		bool oks = cam->SetCameraVideoStreamFormat((vr::ECameraVideoStreamFormat)chosen);
		bool okf = cam->SetCameraFrameBuffering(qsz, ptrs.data(), need);
		camlog("CAM SetFormat=%d SetBuffering=%d", (int)oks, (int)okf);

		vr::HmdVector2_t focal, center;
		vr::EVRDistortionFunctionType dty = vr::VRDistortionFunctionType_None;
		double coeff[8];
		memset(&focal, 0, sizeof(focal));
		memset(&center, 0, sizeof(center));
		memset(coeff, 0, sizeof(coeff));
		bool oki = cam->GetCameraIntrinsics(
		    0, vr::VRTrackedCameraFrameType_Distorted, &focal, &center, &dty, coeff);
		camlog("CAM intrinsics ok=%d focal=(%.2f %.2f) center=(%.2f %.2f) distType=%d", (int)oki,
		       focal.v[0], focal.v[1], center.v[0], center.v[1], (int)dty);
		vr::HmdMatrix44_t proj;
		memset(&proj, 0, sizeof(proj));
		bool okp =
		    cam->GetCameraProjection(0, vr::VRTrackedCameraFrameType_Distorted, 0.1f, 100.0f, &proj);
		camlog("CAM projection ok=%d m00=%.4f m11=%.4f", (int)okp, proj.m[0][0], proj.m[1][1]);

		bool st = cam->StartVideoStream();
		camlog("CAM StartVideoStream -> %d", (int)st);
		int got = 0;
		DWORD t0 = GetTickCount();
		while (GetTickCount() - t0 < 4000) {
			const vr::CameraVideoStreamFrame_t *fr = cam->GetVideoStreamFrame();
			if (!fr) {
				Sleep(2);
				continue;
			}
			if (got < 5 || (got % 40) == 0) {
				camlog("CAM frame seq=%u fmt=%d %ux%u size=%u buf=%u/%u exp=%u rate=%.1f el=%.3f img=%llx",
				       fr->m_nFrameSequence, (int)fr->m_nStreamFormat, fr->m_nWidth, fr->m_nHeight,
				       fr->m_nImageDataSize, fr->m_nBufferIndex, fr->m_nBufferCount,
				       fr->m_nExposureTime, fr->m_flFrameDeliveryRate, fr->m_flFrameElapsedTime,
				       (unsigned long long)fr->m_pImageData);
			}
			if (got == 10 && fr->m_pImageData) {
				int w = (int)fr->m_nWidth, h = (int)fr->m_nHeight;
				const unsigned char *p = (const unsigned char *)(uintptr_t)fr->m_pImageData;
				char bmpPath[MAX_PATH + 32], rawPath[MAX_PATH + 32];
				cam_out_path("cam_frame.bmp", bmpPath, sizeof(bmpPath));
				cam_out_path("cam_frame.raw", rawPath, sizeof(rawPath));
				cam_write_bmp(bmpPath, p, w, h);
				FILE *rf = fopen(rawPath, "wb");
				if (rf) {
					fwrite(p, 1, fr->m_nImageDataSize ? fr->m_nImageDataSize : (size_t)w * h * 3,
					       rf);
					fclose(rf);
				}
			}
			got++;
			cam->ReleaseVideoStreamFrame(fr);
		}
		bool paused = false;
		float el = 0;
		cam->IsVideoStreamActive(&paused, &el);
		camlog("CAM captured %d frames, active paused=%d elapsed=%.2f", got, (int)paused, el);
		cam->StopVideoStream();
		camlog("CAM stopped");
	}
}