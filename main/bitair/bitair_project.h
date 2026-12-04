#ifndef BITAIR_PROJECT_H_
#define BITAIR_PROJECT_H_

// Project name and update repository: the single place to change them.
// Both are Kconfig options (main/Kconfig.projbuild, menu "Project name and
// updates"), so a rename is one line in sdkconfig.defaults. The update
// repository can also be changed at runtime (NVS "updateRepo", PATCH
// /api/system). See docs/naming.md for every other place the name appears.

#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif

#ifndef CONFIG_BITAIR_PROJECT_NAME
#define CONFIG_BITAIR_PROJECT_NAME "AxeAir"
#endif
#ifndef CONFIG_BITAIR_UPDATE_REPO
#define CONFIG_BITAIR_UPDATE_REPO "vortexopenclaw/axeair"
#endif

#define BITAIR_PROJECT_NAME         CONFIG_BITAIR_PROJECT_NAME
#define BITAIR_UPDATE_REPO_DEFAULT  CONFIG_BITAIR_UPDATE_REPO

#endif /* BITAIR_PROJECT_H_ */
