// A libdrm.so with one GPU of the msm driver, for msmTreeTests.py. Its render
// node is /dev/full: a character device that nothing else holds.

#include <errno.h>
#include <libdrm/msm_drm.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <xf86drm.h>

int drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max_devices) {
  static char node[] = "/dev/full";
  static char *nodes[DRM_NODE_MAX];
  static drmDevice device;
  (void)flags;
  nodes[DRM_NODE_RENDER] = node;
  device = (drmDevice){.nodes = nodes, .available_nodes = 1 << DRM_NODE_RENDER, .bustype = DRM_BUS_PLATFORM};
  if (devices && max_devices > 0)
    devices[0] = &device;
  return 1;
}

void drmFreeDevices(drmDevicePtr devices[], int count) {
  (void)devices;
  (void)count;
}

drmVersionPtr drmGetVersion(int fd) {
  (void)fd;
  drmVersionPtr version = calloc(1, sizeof(*version));
  version->name = strdup("msm");
  return version;
}

void drmFreeVersion(drmVersionPtr version) {
  free(version->name);
  free(version);
}

int drmGetMagic(int fd, drm_magic_t *magic) {
  (void)fd;
  (void)magic;
  return -EACCES; // As for a render node
}

int drmAuthMagic(int fd, drm_magic_t magic) {
  (void)fd;
  (void)magic;
  return -EACCES;
}

int drmDropMaster(int fd) {
  (void)fd;
  return -EACCES;
}

int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size) {
  (void)fd;
  struct drm_msm_param *request = data;
  if (index != DRM_MSM_GET_PARAM || size != sizeof(*request))
    return -EINVAL;
  switch (request->param) {
  case MSM_PARAM_CHIP_ID:
    request->value = 0x44070031;
    return 0;
  case MSM_PARAM_MAX_FREQ:
    request->value = 1700000000;
    return 0;
  }
  return -EINVAL;
}
