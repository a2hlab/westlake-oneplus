/*
 * A libthermalclient.so with nothing in it, put in front of the phone's own on the library
 * search path of the camera programs.
 *
 * The camera library loads libthermalclient.so by name and tells the thermal daemon how
 * much data the camera moves.  The real client library does that from a thread which
 * connects to the daemon's socket and, with no daemon, tries again every second for ever;
 * closing a camera waits for that thread and so never returns.  There is no thermal
 * daemon under OpenHarmony to tell, so these calls do nothing.
 */
struct config_instance;

int thermal_bandwidth_client_request(char *client_name, int req_data)
{
    (void)client_name;
    (void)req_data;
    return 0;
}

void thermal_bandwidth_client_cancel_request(char *client_name)
{
    (void)client_name;
}

int thermal_client_request(char *client_name, int req_data)
{
    (void)client_name;
    (void)req_data;
    return 0;
}

int thermal_client_register_callback(char *client_name, int (*callback)(int, void *, void *), void *data)
{
    (void)client_name;
    (void)callback;
    (void)data;
    return -1;             /* no handle: nothing will ever call back */
}

void thermal_client_unregister_callback(int handle)
{
    (void)handle;
}

int thermal_client_config_query(char *algo_type, struct config_instance **configs)
{
    (void)algo_type;
    (void)configs;
    return 0;              /* no configurations */
}

int thermal_client_config_set(struct config_instance *configs, unsigned int count)
{
    (void)configs;
    (void)count;
    return -1;
}

void thermal_client_config_cleanup(struct config_instance *configs, unsigned int count)
{
    (void)configs;
    (void)count;
}
