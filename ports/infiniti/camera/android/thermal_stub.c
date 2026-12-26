/*
 * Stand-in libthermalclient.so bound in dodge-camd's private mount namespace.
 * Prevents CamX's thermal client thread from retrying a non-existent thermal
 * socket forever and hanging camera close.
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
    return -1;
}

void thermal_client_unregister_callback(int handle)
{
    (void)handle;
}

int thermal_client_config_query(char *algo_type, struct config_instance **configs)
{
    (void)algo_type;
    (void)configs;
    return 0;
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
