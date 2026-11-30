// SPDX-License-Identifier: BSD-3-Clause
/*
 * location-client: ask OpenHarmony's location service for GNSS positions, the way an
 * application does (public NDK interface, liblocation_ndk.so).  Test tool.
 *
 *   location-client            print whether location is switched on
 *   location-client SECONDS    request positions (navigation scene: GNSS, every second)
 *                              for that long and count what comes
 *
 * Positions are never printed: only how many came, from which source, and their accuracy.
 * Needs the location permissions, which the shell does not have: run it under a service's
 * access token (../misc as-token, e.g. "as-token locationhub location-client 30").
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <LocationKit/oh_location.h>
#include <LocationKit/oh_location_type.h>

static int g_count;

static void on_location(Location_Info *location, void *user)
{
	Location_BasicInfo info = OH_LocationInfo_GetBasicInfo(location);

	(void)user;
	if (++g_count <= 5)
		printf("  position %d: source type %d, accuracy %.0f m\n", g_count, (int)info.locationSourceType,
		       info.accuracy);
}

int main(int argc, char **argv)
{
	bool enabled = false;
	Location_ResultCode ret = OH_Location_IsLocatingEnabled(&enabled);
	Location_RequestConfig *config;
	int seconds;

	setvbuf(stdout, NULL, _IOLBF, 0);
	printf("location switch: %s (result %d)\n", enabled ? "on" : "off", (int)ret);
	if (argc < 2)
		return 0;
	seconds = atoi(argv[1]);
	config = OH_Location_CreateRequestConfig();
	OH_LocationRequestConfig_SetUseScene(config, LOCATION_USE_SCENE_NAVIGATION);
	OH_LocationRequestConfig_SetInterval(config, 1);
	OH_LocationRequestConfig_SetCallback(config, on_location, NULL);
	ret = OH_Location_StartLocating(config);
	printf("start locating: result %d%s\n", (int)ret,
	       ret == LOCATION_SUCCESS ? "" : ret == LOCATION_PERMISSION_DENIED ? " (permission denied)" :
	       ret == LOCATION_SWITCH_OFF ? " (location is switched off)" :
	       ret == LOCATION_SERVICE_UNAVAILABLE ? " (service unavailable)" : "");
	if (ret != LOCATION_SUCCESS)
		return 1;
	sleep(seconds);
	ret = OH_Location_StopLocating(config);
	printf("stop locating: result %d; %d positions in %d s\n", (int)ret, g_count, seconds);
	OH_Location_DestroyRequestConfig(config);
	return 0;
}
