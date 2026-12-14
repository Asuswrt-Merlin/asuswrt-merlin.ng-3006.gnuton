/* RT-BE58U prebuilt amas_lib.o and nt_mail.o still call these hooks
 * when the firmware is built without the DPI engine.
 */
#include <stddef.h>
#include <stdint.h>

int check_tdts_module_exist(void)
{
	return 0;
}

int check_bwdpi_nvram_setting(void)
{
	return 0;
}

int check_wrs_switch(void)
{
	return 0;
}

int get_fw_mesh_extender(void **output, unsigned int *used_len)
{
	if (output)
		*output = NULL;
	if (used_len)
		*used_len = 0;
	return -1;
}

/* Keep the unavailable UDB entry type opaque in non-DPI builds. */
struct udb_ioctl_entry;

int get_fw_user_list(struct udb_ioctl_entry **output, uint32_t *used_len)
{
	if (output)
		*output = NULL;
	if (used_len)
		*used_len = 0;
	return -1;
}

int mesh_set_extender(char *macstr, uint8_t action)
{
	(void)macstr;
	(void)action;
	return -1;
}
