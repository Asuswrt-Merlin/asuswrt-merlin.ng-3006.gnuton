/*
 * Stub for builds with the Ookla speedtest disabled (RTCONFIG_OOKLA=n).
 *
 * The prebuilt libwebapi.so still references ookla_eos_support(), which is
 * otherwise provided only by ookla_utils.c. Report the feature as
 * end-of-support so no Ookla-dependent UI is exposed.
 */
int ookla_eos_support(void)
{
	return 1;
}
