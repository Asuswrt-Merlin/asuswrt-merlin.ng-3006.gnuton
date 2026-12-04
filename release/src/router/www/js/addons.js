/*
 * Add-ons WebUI (3006)
 *
 * Implements the five Apps_Addons*.asp shells against
 * docs/addons/api-contract.md. The browser never supplies a command, shell,
 * filesystem path, or package URL. Requests use the fixed op set and the
 * documented JSON envelope only.
 *
 * Compatibility notes:
 *  - appGet requires name(arg) and may wrap the payload under the hook key;
 *  - raw/external operations use "name", never the add-on "id";
 *  - remove uses purge:true only for the typed DELETE path;
 *  - addons_detail accepts both addon/installed and logs/log shapes;
 *  - addons_entware accepts both the contract and the legacy flat shape;
 *  - entware.bootstrap has no storage-candidate field yet, so the selected
 *    candidate is UI state and the manager chooses the validated mount.
 * See the WebUI report for the mismatch list.
 */

(function () {
	"use strict";

	var PAGE_FILES = {
		discover: "Apps_Addons.asp",
		installed: "Apps_Addons_Installed.asp",
		updates: "Apps_Addons_Updates.asp",
		activity: "Apps_Addons_Activity.asp",
		settings: "Apps_Addons_Settings.asp"
	};

	var PAGE_HOOKS = {
		discover: "addons_catalog",
		installed: "addons_installed",
		updates: "addons_updates",
		activity: "addons_job",
		settings: "addons_settings",
		raw: "addons_raw",
		detail: "addons_detail",
		entware: "addons_entware"
	};

	var ALLOWED_VIEWS = {
		discover: ["default", "detail", "install", "raw", "raw-detail", "raw-install"],
		installed: ["default", "detail", "remove", "revocation", "review"],
		updates: ["default", "update"],
		activity: ["default", "job"],
		settings: ["default", "setup", "adopt", "conflict", "recovery", "advanced", "safe-mode", "diagnostics", "entware-remove", "storage"]
	};

	var MUTATION_OPS = {
		"catalog.refresh": 1,
		"install": 1,
		"update": 1,
		"remove": 1,
		"rollback": 1,
		"start": 1,
		"stop": 1,
		"restart": 1,
		"job.cancel": 1,
		"settings.set": 1,
		"raw.install": 1,
		"raw.update": 1,
		"raw.remove": 1,
		"external.manage": 1,
		"external.unmanage": 1,
		"pause_all": 1,
		"resume_all": 1,
		"state.reset": 1,
		"entware.bootstrap": 1,
		"entware.adopt": 1,
		"entware.repair": 1,
		"entware.remove": 1,
		"advanced.enable": 1,
		"advanced.disable": 1,
		"diagnostics.export": 1,
		"reauth": 1
	};

	var SETTINGS_KEYS = ["channel", "auto_update", "advanced", "allow_wan_exposure", "safe_mode", "refresh_hours"];

	var ID_RE = /^[a-z][a-z0-9-]{0,31}(\.[a-z][a-z0-9-]{0,31}){1,2}$/;
	var VERSION_RE = /^[0-9]+(\.[0-9]+){1,3}([-+~][0-9A-Za-z.+~-]{1,24})?$/;
	var PACKAGE_RE = /^[a-z0-9][a-z0-9+.-]{0,63}$/;
	var JOB_RE = /^[A-Za-z0-9._-]{1,128}$/;
	var SAFE_TOKEN_RE = /^[A-Za-z0-9._:-]{1,128}$/;
	var SECTION_RE = /^(overview|config|logs)$/;
	var STEP_RE = /^(storage|entware|verify|install)$/;
	var CATEGORY_RE = /^(media|network|storage|security|monitoring|utilities|development|system)$/;

	var CATEGORY_ABBR = {
		media: "M",
		network: "N",
		storage: "S",
		security: "!",
		monitoring: "O",
		utilities: "U",
		development: "D",
		system: "Y"
	};

	var STATE_LABELS = {
		running: "Running",
		installed: "Installed",
		stopped: "Stopped",
		starting: "Starting",
		failed: "Failed",
		needs_review: "Needs review",
		storage_offline: "Storage disconnected",
		incompatible: "Incompatible",
		revoked: "Revoked",
		external: "External",
		not_installed: "Not installed",
		updating: "Updating",
		queued: "Queued",
		cancelling: "Cancel requested",
		succeeded: "Succeeded",
		committed: "Succeeded",
		rolled_back: "Rolled back",
		rollback_failed: "Rollback failed",
		interrupted: "Interrupted",
		cancelled: "Cancelled",
		unknown: "Unknown"
	};

	var ERROR_TITLES = {
		E_INVALID: "That request wasn't valid",
		E_NOT_FOUND: "We couldn't find that item",
		E_AUTH: "Your session expired",
		E_CSRF: "Security check failed",
		E_RATE_LIMIT: "Too many attempts",
		E_TIMEOUT: "The router took too long",
		E_BUSY: "Another operation is running",
		E_UNSUPPORTED: "Not supported on this router",
		E_INCOMPATIBLE: "Not compatible with this firmware",
		E_NO_ENTWARE: "Entware isn't set up",
		E_STORAGE: "There's a storage problem",
		E_STORAGE_OFFLINE: "USB storage disconnected",
		E_JFFS: "Router storage is unavailable",
		E_DISK_FULL: "Not enough disk space",
		E_CLOCK: "The router clock isn't set",
		E_IO: "Couldn't read or write a file",
		E_KEY: "Signing-key problem",
		E_STATE_CORRUPT: "Add-on state is damaged",
		E_SIGNATURE: "The catalog couldn't be verified",
		E_HASH: "The download was damaged or altered",
		E_INDEX_EXPIRED: "The catalog is out of date",
		E_INDEX_ROLLBACK: "The catalog is older than the installed copy",
		E_REVOKED: "This version was revoked",
		E_DEPENDENCY: "A dependency is missing or conflicts",
		E_CONFLICT: "Another package conflicts",
		E_PERMISSION: "A permission or WAN setting is missing",
		E_DNS_APPLY: "The DNS change failed validation",
		E_SERVICE_FAILED: "The service didn't start",
		E_ROLLBACK_FAILED: "Recovery didn't finish",
		E_INTERRUPTED: "The job was interrupted",
		E_UNAVAILABLE: "The add-on manager is unavailable"
	};

	var PERMISSION_LABELS = {
		"service.background": ["Run a background service", "Runs as a dedicated user unless root is declared."],
		"network.open_port": ["Open a network port", "Accepts connections on the declared protocol, port, and scope."],
		"network.outbound": ["Connect to the internet", "Disclosure only; the manager does not filter outbound traffic."],
		"firewall.forward": ["Forward a port", "Adds a manager-owned firewall forwarding rule."],
		"dns.record": ["Publish a DNS record", "Adds a manager-owned DNS record for a private zone."],
		"dns.upstream": ["Use a DNS upstream", "Forwards a private domain to the declared resolver."],
		"storage.write": ["Write to Add-ons storage", "Uses the Add-ons data directory on USB storage."],
		"usb": ["Require USB storage", "Requires a POSIX filesystem such as ext4 or ext3."],
		"root": ["Run as root", "A flaw in this add-on could compromise the router."]
	};

var DICT = {
		"Addons_About": "<#Addons_About#>",
		"Addons_About_Storage": "<#Addons_About_Storage#>",
		"Addons_About_Usb": "<#Addons_About_Usb#>",
		"Addons_Actions": "<#Addons_Actions#>",
		"Addons_Active_Job": "<#Addons_Active_Job#>",
		"Addons_Activity_Load_Error": "<#Addons_Activity_Load_Error#>",
		"Addons_Activity_Subtitle": "<#Addons_Activity_Subtitle#>",
		"Addons_Addon_Updates": "<#Addons_Addon_Updates#>",
		"Addons_Addons": "<#Addons_Addons#>",
		"Addons_Addons_Need_Review": "<#Addons_Addons_Need_Review#>",
		"Addons_Adopt": "<#Addons_Adopt#>",
		"Addons_Adopt_About": "<#Addons_Adopt_About#>",
		"Addons_Adopt_Ack": "<#Addons_Adopt_Ack#>",
		"Addons_Adopt_Ack_Required": "<#Addons_Adopt_Ack_Required#>",
		"Addons_Adopt_Entware": "<#Addons_Adopt_Entware#>",
		"Addons_Adopt_Inspect": "<#Addons_Adopt_Inspect#>",
		"Addons_Adopt_Warning": "<#Addons_Adopt_Warning#>",
		"Addons_Advanced_About": "<#Addons_Advanced_About#>",
		"Addons_Advanced_Ack": "<#Addons_Advanced_Ack#>",
		"Addons_Advanced_Ack_Required": "<#Addons_Advanced_Ack_Required#>",
		"Addons_Advanced_Change_1": "<#Addons_Advanced_Change_1#>",
		"Addons_Advanced_Change_2": "<#Addons_Advanced_Change_2#>",
		"Addons_Advanced_Change_3": "<#Addons_Advanced_Change_3#>",
		"Addons_Advanced_Changes": "<#Addons_Advanced_Changes#>",
		"Addons_Advanced_Mode": "<#Addons_Advanced_Mode#>",
		"Addons_Advanced_Off": "<#Addons_Advanced_Off#>",
		"Addons_Advanced_Off_Confirm": "<#Addons_Advanced_Off_Confirm#>",
		"Addons_Advanced_On": "<#Addons_Advanced_On#>",
		"Addons_Advanced_Packages": "<#Addons_Advanced_Packages#>",
		"Addons_Advanced_Recovery": "<#Addons_Advanced_Recovery#>",
		"Addons_Advanced_Remove": "<#Addons_Advanced_Remove#>",
		"Addons_All": "<#Addons_All#>",
		"Addons_All_Categories": "<#Addons_All_Categories#>",
		"Addons_All_Up_To_Date": "<#Addons_All_Up_To_Date#>",
		"Addons_Already_Managed": "<#Addons_Already_Managed#>",
		"Addons_Already_Up_To_Date": "<#Addons_Already_Up_To_Date#>",
		"Addons_Auto_All": "<#Addons_Auto_All#>",
		"Addons_Auto_Off": "<#Addons_Auto_Off#>",
		"Addons_Auto_Security": "<#Addons_Auto_Security#>",
		"Addons_Auto_Start": "<#Addons_Auto_Start#>",
		"Addons_Auto_Update": "<#Addons_Auto_Update#>",
		"Addons_Auto_Update_Help": "<#Addons_Auto_Update_Help#>",
		"Addons_Available": "<#Addons_Available#>",
		"Addons_Back": "<#Addons_Back#>",
		"Addons_Back_To_Activity": "<#Addons_Back_To_Activity#>",
		"Addons_Back_To_Discover": "<#Addons_Back_To_Discover#>",
		"Addons_Back_To_Router": "<#Addons_Back_To_Router#>",
		"Addons_Blocked": "<#Addons_Blocked#>",
		"Addons_Bootstrap_No_Metadata": "<#Addons_Bootstrap_No_Metadata#>",
		"Addons_Breadcrumb": "<#Addons_Breadcrumb#>",
		"Addons_Browse_Addons": "<#Addons_Browse_Addons#>",
		"Addons_Bundle_1": "<#Addons_Bundle_1#>",
		"Addons_Bundle_2": "<#Addons_Bundle_2#>",
		"Addons_Bundle_3": "<#Addons_Bundle_3#>",
		"Addons_Bundle_4": "<#Addons_Bundle_4#>",
		"Addons_Bundle_Contents": "<#Addons_Bundle_Contents#>",
		"Addons_Bundle_Created": "<#Addons_Bundle_Created#>",
		"Addons_Bundle_Limit": "<#Addons_Bundle_Limit#>",
		"Addons_Bundle_Not_Available": "<#Addons_Bundle_Not_Available#>",
		"Addons_Busy_Addon": "<#Addons_Busy_Addon#>",
		"Addons_Busy_Job": "<#Addons_Busy_Job#>",
		"Addons_CLI_Instructions": "<#Addons_CLI_Instructions#>",
		"Addons_CVE": "<#Addons_CVE#>",
		"Addons_Cached": "<#Addons_Cached#>",
		"Addons_Cancel": "<#Addons_Cancel#>",
		"Addons_Cancel_Requested": "<#Addons_Cancel_Requested#>",
		"Addons_Cancel_Unavailable": "<#Addons_Cancel_Unavailable#>",
		"Addons_Catalog": "<#Addons_Catalog#>",
		"Addons_Catalog_Current": "<#Addons_Catalog_Current#>",
		"Addons_Catalog_Expired": "<#Addons_Catalog_Expired#>",
		"Addons_Catalog_Invalid": "<#Addons_Catalog_Invalid#>",
		"Addons_Catalog_Load_Error": "<#Addons_Catalog_Load_Error#>",
		"Addons_Catalog_Not_Available": "<#Addons_Catalog_Not_Available#>",
		"Addons_Catalog_Not_Usable": "<#Addons_Catalog_Not_Usable#>",
		"Addons_Catalog_Problem": "<#Addons_Catalog_Problem#>",
		"Addons_Catalog_Problem_Impact": "<#Addons_Catalog_Problem_Impact#>",
		"Addons_Catalog_Stale": "<#Addons_Catalog_Stale#>",
		"Addons_Catalog_Stale_Impact": "<#Addons_Catalog_Stale_Impact#>",
		"Addons_Catalog_Unavailable": "<#Addons_Catalog_Unavailable#>",
		"Addons_Catalog_Unavailable_Text": "<#Addons_Catalog_Unavailable_Text#>",
		"Addons_Category": "<#Addons_Category#>",
		"Addons_Change_Storage": "<#Addons_Change_Storage#>",
		"Addons_Changelog": "<#Addons_Changelog#>",
		"Addons_Channel": "<#Addons_Channel#>",
		"Addons_Channel_Help": "<#Addons_Channel_Help#>",
		"Addons_Check_Again": "<#Addons_Check_Again#>",
		"Addons_Check_Storage": "<#Addons_Check_Storage#>",
		"Addons_Checking_Installed": "<#Addons_Checking_Installed#>",
		"Addons_Checking_Status": "<#Addons_Checking_Status#>",
		"Addons_Checking_Updates": "<#Addons_Checking_Updates#>",
		"Addons_Clear_Filters": "<#Addons_Clear_Filters#>",
		"Addons_Clock_Impact": "<#Addons_Clock_Impact#>",
		"Addons_Clock_Unsynchronized": "<#Addons_Clock_Unsynchronized#>",
		"Addons_Compatible_Only": "<#Addons_Compatible_Only#>",
		"Addons_Config_Field": "<#Addons_Config_Field#>",
		"Addons_Config_Read_Only": "<#Addons_Config_Read_Only#>",
		"Addons_Configuration": "<#Addons_Configuration#>",
		"Addons_Configuration_After": "<#Addons_Configuration_After#>",
		"Addons_Confirm_Password": "<#Addons_Confirm_Password#>",
		"Addons_Confirmed_Ago": "<#Addons_Confirmed_Ago#>",
		"Addons_Confirmed_Just_Now": "<#Addons_Confirmed_Just_Now#>",
		"Addons_Conflict_About": "<#Addons_Conflict_About#>",
		"Addons_Conflict_Indicator_Generic": "<#Addons_Conflict_Indicator_Generic#>",
		"Addons_Conflict_No_Override": "<#Addons_Conflict_No_Override#>",
		"Addons_Consent_Ack": "<#Addons_Consent_Ack#>",
		"Addons_Consent_Required": "<#Addons_Consent_Required#>",
		"Addons_Continue": "<#Addons_Continue#>",
		"Addons_Copied": "<#Addons_Copied#>",
		"Addons_Copy_CLI": "<#Addons_Copy_CLI#>",
		"Addons_Copy_Diagnostics": "<#Addons_Copy_Diagnostics#>",
		"Addons_Copy_Failed": "<#Addons_Copy_Failed#>",
		"Addons_Copy_Log": "<#Addons_Copy_Log#>",
		"Addons_Copy_Summary": "<#Addons_Copy_Summary#>",
		"Addons_Couldnt_Load": "<#Addons_Couldnt_Load#>",
		"Addons_Critical_Revocation": "<#Addons_Critical_Revocation#>",
		"Addons_Critical_Revocation_Impact": "<#Addons_Critical_Revocation_Impact#>",
		"Addons_Current": "<#Addons_Current#>",
		"Addons_DNS": "<#Addons_DNS#>",
		"Addons_Data_Kept": "<#Addons_Data_Kept#>",
		"Addons_Data_Kept_At": "<#Addons_Data_Kept_At#>",
		"Addons_Data_Location": "<#Addons_Data_Location#>",
		"Addons_Declared": "<#Addons_Declared#>",
		"Addons_Delete_Data": "<#Addons_Delete_Data#>",
		"Addons_Delete_Data_Warning": "<#Addons_Delete_Data_Warning#>",
		"Addons_Dependencies": "<#Addons_Dependencies#>",
		"Addons_Dependencies_Added": "<#Addons_Dependencies_Added#>",
		"Addons_Dependencies_Removed": "<#Addons_Dependencies_Removed#>",
		"Addons_Dependencies_Upgraded": "<#Addons_Dependencies_Upgraded#>",
		"Addons_Dependency": "<#Addons_Dependency#>",
		"Addons_Dependency_Delta": "<#Addons_Dependency_Delta#>",
		"Addons_Dependency_Read_Only": "<#Addons_Dependency_Read_Only#>",
		"Addons_Dependents": "<#Addons_Dependents#>",
		"Addons_Description": "<#Addons_Description#>",
		"Addons_Detail_Sections": "<#Addons_Detail_Sections#>",
		"Addons_Details": "<#Addons_Details#>",
		"Addons_Detected_Indicators": "<#Addons_Detected_Indicators#>",
		"Addons_Device": "<#Addons_Device#>",
		"Addons_Diagnostics": "<#Addons_Diagnostics#>",
		"Addons_Diagnostics_About": "<#Addons_Diagnostics_About#>",
		"Addons_Diagnostics_CLI": "<#Addons_Diagnostics_CLI#>",
		"Addons_Disable_WAN": "<#Addons_Disable_WAN#>",
		"Addons_Discard": "<#Addons_Discard#>",
		"Addons_Discard_Text": "<#Addons_Discard_Text#>",
		"Addons_Discard_Title": "<#Addons_Discard_Title#>",
		"Addons_Discover_Raw_Note": "<#Addons_Discover_Raw_Note#>",
		"Addons_Discover_Subtitle": "<#Addons_Discover_Subtitle#>",
		"Addons_Disk_Delta": "<#Addons_Disk_Delta#>",
		"Addons_Disk_Low": "<#Addons_Disk_Low#>",
		"Addons_Disk_Low_Impact": "<#Addons_Disk_Low_Impact#>",
		"Addons_Dismiss": "<#Addons_Dismiss#>",
		"Addons_Done": "<#Addons_Done#>",
		"Addons_Download_Bundle": "<#Addons_Download_Bundle#>",
		"Addons_Download_Log": "<#Addons_Download_Log#>",
		"Addons_Duration": "<#Addons_Duration#>",
		"Addons_Elapsed": "<#Addons_Elapsed#>",
		"Addons_Eligible": "<#Addons_Eligible#>",
		"Addons_Enable_Advanced": "<#Addons_Enable_Advanced#>",
		"Addons_Enable_WAN": "<#Addons_Enable_WAN#>",
		"Addons_Entware": "<#Addons_Entware#>",
		"Addons_Entware_Already": "<#Addons_Entware_Already#>",
		"Addons_Entware_Check": "<#Addons_Entware_Check#>",
		"Addons_Entware_Conflict": "<#Addons_Entware_Conflict#>",
		"Addons_Entware_Conflict_Impact": "<#Addons_Entware_Conflict_Impact#>",
		"Addons_Entware_Conflict_Reason": "<#Addons_Entware_Conflict_Reason#>",
		"Addons_Entware_Needs_Repair": "<#Addons_Entware_Needs_Repair#>",
		"Addons_Entware_None": "<#Addons_Entware_None#>",
		"Addons_Entware_Not_Ready": "<#Addons_Entware_Not_Ready#>",
		"Addons_Entware_Not_Set_Up": "<#Addons_Entware_Not_Set_Up#>",
		"Addons_Entware_Not_Set_Up_Impact": "<#Addons_Entware_Not_Set_Up_Impact#>",
		"Addons_Entware_Not_Set_Up_Reason": "<#Addons_Entware_Not_Set_Up_Reason#>",
		"Addons_Entware_Ready": "<#Addons_Entware_Ready#>",
		"Addons_External": "<#Addons_External#>",
		"Addons_External_HTTP": "<#Addons_External_HTTP#>",
		"Addons_External_Interface": "<#Addons_External_Interface#>",
		"Addons_External_Locked": "<#Addons_External_Locked#>",
		"Addons_External_Manage_About": "<#Addons_External_Manage_About#>",
		"Addons_External_Manage_Ack": "<#Addons_External_Manage_Ack#>",
		"Addons_External_Managed": "<#Addons_External_Managed#>",
		"Addons_External_Not_Supervised": "<#Addons_External_Not_Supervised#>",
		"Addons_External_Read_Only": "<#Addons_External_Read_Only#>",
		"Addons_External_Warning": "<#Addons_External_Warning#>",
		"Addons_Filesystem": "<#Addons_Filesystem#>",
		"Addons_Firewall": "<#Addons_Firewall#>",
		"Addons_Firewall_DNS": "<#Addons_Firewall_DNS#>",
		"Addons_Fixed_In": "<#Addons_Fixed_In#>",
		"Addons_Free": "<#Addons_Free#>",
		"Addons_Free_Label": "<#Addons_Free_Label#>",
		"Addons_Fresh_Reauth": "<#Addons_Fresh_Reauth#>",
		"Addons_Generated": "<#Addons_Generated#>",
		"Addons_Get_Help": "<#Addons_Get_Help#>",
		"Addons_HTTPS_Password": "<#Addons_HTTPS_Password#>",
		"Addons_HTTPS_Required": "<#Addons_HTTPS_Required#>",
		"Addons_HTTP_Read_Only": "<#Addons_HTTP_Read_Only#>",
		"Addons_Health": "<#Addons_Health#>",
		"Addons_History": "<#Addons_History#>",
		"Addons_Incompatible": "<#Addons_Incompatible#>",
		"Addons_Incompatible_Reason": "<#Addons_Incompatible_Reason#>",
		"Addons_Init_Scripts": "<#Addons_Init_Scripts#>",
		"Addons_Install": "<#Addons_Install#>",
		"Addons_Install_About": "<#Addons_Install_About#>",
		"Addons_Install_Ack": "<#Addons_Install_Ack#>",
		"Addons_Install_Entware": "<#Addons_Install_Entware#>",
		"Addons_Install_Queued": "<#Addons_Install_Queued#>",
		"Addons_Install_Step_1": "<#Addons_Install_Step_1#>",
		"Addons_Install_Step_2": "<#Addons_Install_Step_2#>",
		"Addons_Install_Step_3": "<#Addons_Install_Step_3#>",
		"Addons_Install_Step_4": "<#Addons_Install_Step_4#>",
		"Addons_Install_Title": "<#Addons_Install_Title#>",
		"Addons_Install_Unverified": "<#Addons_Install_Unverified#>",
		"Addons_Installed": "<#Addons_Installed#>",
		"Addons_Installed_Caption": "<#Addons_Installed_Caption#>",
		"Addons_Installed_Load_Error": "<#Addons_Installed_Load_Error#>",
		"Addons_Installed_Subtitle": "<#Addons_Installed_Subtitle#>",
		"Addons_Invalid_Refresh": "<#Addons_Invalid_Refresh#>",
		"Addons_Invalid_Request": "<#Addons_Invalid_Request#>",
		"Addons_Invalid_Response": "<#Addons_Invalid_Response#>",
		"Addons_Job": "<#Addons_Job#>",
		"Addons_Job_Failed": "<#Addons_Job_Failed#>",
		"Addons_Job_Interrupted": "<#Addons_Job_Interrupted#>",
		"Addons_Job_Interrupted_Impact": "<#Addons_Job_Interrupted_Impact#>",
		"Addons_Job_Not_Available": "<#Addons_Job_Not_Available#>",
		"Addons_Job_Unknown_Manager": "<#Addons_Job_Unknown_Manager#>",
		"Addons_Keep_Backups": "<#Addons_Keep_Backups#>",
		"Addons_Keep_Data": "<#Addons_Keep_Data#>",
		"Addons_Keep_Disabled": "<#Addons_Keep_Disabled#>",
		"Addons_Keep_Download_Master": "<#Addons_Keep_Download_Master#>",
		"Addons_Keep_With_Warning": "<#Addons_Keep_With_Warning#>",
		"Addons_Last_Checked": "<#Addons_Last_Checked#>",
		"Addons_Last_Job": "<#Addons_Last_Job#>",
		"Addons_License": "<#Addons_License#>",
		"Addons_Limited_Bundle": "<#Addons_Limited_Bundle#>",
		"Addons_Limited_Mode": "<#Addons_Limited_Mode#>",
		"Addons_Loading": "<#Addons_Loading#>",
		"Addons_Loading_Activity": "<#Addons_Loading_Activity#>",
		"Addons_Loading_Catalog": "<#Addons_Loading_Catalog#>",
		"Addons_Loading_Details": "<#Addons_Loading_Details#>",
		"Addons_Loading_Entware": "<#Addons_Loading_Entware#>",
		"Addons_Loading_Raw": "<#Addons_Loading_Raw#>",
		"Addons_Loading_Settings": "<#Addons_Loading_Settings#>",
		"Addons_Log_Tail": "<#Addons_Log_Tail#>",
		"Addons_Logs": "<#Addons_Logs#>",
		"Addons_Manage": "<#Addons_Manage#>",
		"Addons_Manage_Advanced": "<#Addons_Manage_Advanced#>",
		"Addons_Manage_External": "<#Addons_Manage_External#>",
		"Addons_Managed": "<#Addons_Managed#>",
		"Addons_Manager": "<#Addons_Manager#>",
		"Addons_Manager_Unavailable": "<#Addons_Manager_Unavailable#>",
		"Addons_Manager_Unavailable_Impact": "<#Addons_Manager_Unavailable_Impact#>",
		"Addons_Manager_Unavailable_Reason": "<#Addons_Manager_Unavailable_Reason#>",
		"Addons_Manager_Version": "<#Addons_Manager_Version#>",
		"Addons_Manual_Only": "<#Addons_Manual_Only#>",
		"Addons_Manual_Review": "<#Addons_Manual_Review#>",
		"Addons_Menu": "<#Addons_Menu#>",
		"Addons_Minutes_Ago": "<#Addons_Minutes_Ago#>",
		"Addons_Mount": "<#Addons_Mount#>",
		"Addons_Mutations_Unavailable": "<#Addons_Mutations_Unavailable#>",
		"Addons_Name": "<#Addons_Name#>",
		"Addons_Need_Review": "<#Addons_Need_Review#>",
		"Addons_Need_Review_Impact": "<#Addons_Need_Review_Impact#>",
		"Addons_Needs_Review": "<#Addons_Needs_Review#>",
		"Addons_Needs_Review_Reason": "<#Addons_Needs_Review_Reason#>",
		"Addons_Network_Error": "<#Addons_Network_Error#>",
		"Addons_Network_Exposure": "<#Addons_Network_Exposure#>",
		"Addons_No": "<#Addons_No#>",
		"Addons_No_Activity": "<#Addons_No_Activity#>",
		"Addons_No_Activity_Text": "<#Addons_No_Activity_Text#>",
		"Addons_No_Addon_Log_Hook": "<#Addons_No_Addon_Log_Hook#>",
		"Addons_No_Addons": "<#Addons_No_Addons#>",
		"Addons_No_Addons_Text": "<#Addons_No_Addons_Text#>",
		"Addons_No_Changelog": "<#Addons_No_Changelog#>",
		"Addons_No_Config": "<#Addons_No_Config#>",
		"Addons_No_Dependencies": "<#Addons_No_Dependencies#>",
		"Addons_No_Dependency_Changes": "<#Addons_No_Dependency_Changes#>",
		"Addons_No_Description": "<#Addons_No_Description#>",
		"Addons_No_Entware_Found": "<#Addons_No_Entware_Found#>",
		"Addons_No_Firewall_DNS": "<#Addons_No_Firewall_DNS#>",
		"Addons_No_History_Hook": "<#Addons_No_History_Hook#>",
		"Addons_No_Log_Yet": "<#Addons_No_Log_Yet#>",
		"Addons_No_Logs": "<#Addons_No_Logs#>",
		"Addons_No_Package_List": "<#Addons_No_Package_List#>",
		"Addons_No_Package_List_Text": "<#Addons_No_Package_List_Text#>",
		"Addons_No_Permission_Data": "<#Addons_No_Permission_Data#>",
		"Addons_No_Recovery": "<#Addons_No_Recovery#>",
		"Addons_No_Restart": "<#Addons_No_Restart#>",
		"Addons_No_Results": "<#Addons_No_Results#>",
		"Addons_No_Review": "<#Addons_No_Review#>",
		"Addons_No_Storage_Candidates": "<#Addons_No_Storage_Candidates#>",
		"Addons_No_Summary": "<#Addons_No_Summary#>",
		"Addons_No_Web_Interface": "<#Addons_No_Web_Interface#>",
		"Addons_Not_Available": "<#Addons_Not_Available#>",
		"Addons_Not_Available_Text": "<#Addons_Not_Available_Text#>",
		"Addons_Not_Found": "<#Addons_Not_Found#>",
		"Addons_Not_In_Catalog": "<#Addons_Not_In_Catalog#>",
		"Addons_Not_Included": "<#Addons_Not_Included#>",
		"Addons_Not_Installed": "<#Addons_Not_Installed#>",
		"Addons_Not_Installed_Message": "<#Addons_Not_Installed_Message#>",
		"Addons_Not_Managed": "<#Addons_Not_Managed#>",
		"Addons_Not_Set_Up_Text": "<#Addons_Not_Set_Up_Text#>",
		"Addons_Not_Set_Up_Yet": "<#Addons_Not_Set_Up_Yet#>",
		"Addons_Nothing_Installed": "<#Addons_Nothing_Installed#>",
		"Addons_Nothing_Installed_Text": "<#Addons_Nothing_Installed_Text#>",
		"Addons_Of": "<#Addons_Of#>",
		"Addons_Offline_Cache": "<#Addons_Offline_Cache#>",
		"Addons_Only_External": "<#Addons_Only_External#>",
		"Addons_Open_Activity": "<#Addons_Open_Activity#>",
		"Addons_Open_Download_Master": "<#Addons_Open_Download_Master#>",
		"Addons_Open_HTTPS": "<#Addons_Open_HTTPS#>",
		"Addons_Open_Interface": "<#Addons_Open_Interface#>",
		"Addons_Open_Recovery": "<#Addons_Open_Recovery#>",
		"Addons_Open_Settings": "<#Addons_Open_Settings#>",
		"Addons_Operation": "<#Addons_Operation#>",
		"Addons_Overview": "<#Addons_Overview#>",
		"Addons_Ownership": "<#Addons_Ownership#>",
		"Addons_Package": "<#Addons_Package#>",
		"Addons_Package_Not_Available": "<#Addons_Package_Not_Available#>",
		"Addons_Packages": "<#Addons_Packages#>",
		"Addons_Password_Never_Stored": "<#Addons_Password_Never_Stored#>",
		"Addons_Password_Reauth": "<#Addons_Password_Reauth#>",
		"Addons_Password_Required": "<#Addons_Password_Required#>",
		"Addons_Pause_About": "<#Addons_Pause_About#>",
		"Addons_Pause_All": "<#Addons_Pause_All#>",
		"Addons_Pause_Confirm": "<#Addons_Pause_Confirm#>",
		"Addons_Pause_Keep_1": "<#Addons_Pause_Keep_1#>",
		"Addons_Pause_Keep_2": "<#Addons_Pause_Keep_2#>",
		"Addons_Pause_Stop_1": "<#Addons_Pause_Stop_1#>",
		"Addons_Pause_Stop_2": "<#Addons_Pause_Stop_2#>",
		"Addons_Pause_Stop_3": "<#Addons_Pause_Stop_3#>",
		"Addons_Paused": "<#Addons_Paused#>",
		"Addons_Permission_Delta": "<#Addons_Permission_Delta#>",
		"Addons_Permission_Delta_Changed": "<#Addons_Permission_Delta_Changed#>",
		"Addons_Permission_Delta_None": "<#Addons_Permission_Delta_None#>",
		"Addons_Permissions": "<#Addons_Permissions#>",
		"Addons_Permissions_Added": "<#Addons_Permissions_Added#>",
		"Addons_Permissions_Changed": "<#Addons_Permissions_Changed#>",
		"Addons_Permissions_Changed_Warning": "<#Addons_Permissions_Changed_Warning#>",
		"Addons_Permissions_Removed": "<#Addons_Permissions_Removed#>",
		"Addons_Permissions_Unchanged": "<#Addons_Permissions_Unchanged#>",
		"Addons_Position": "<#Addons_Position#>",
		"Addons_Progress": "<#Addons_Progress#>",
		"Addons_Publisher": "<#Addons_Publisher#>",
		"Addons_Queue": "<#Addons_Queue#>",
		"Addons_Queued_Close": "<#Addons_Queued_Close#>",
		"Addons_Raw_Ack": "<#Addons_Raw_Ack#>",
		"Addons_Raw_Blocked": "<#Addons_Raw_Blocked#>",
		"Addons_Raw_Blocked_Short": "<#Addons_Raw_Blocked_Short#>",
		"Addons_Raw_Gate": "<#Addons_Raw_Gate#>",
		"Addons_Raw_No_Hash": "<#Addons_Raw_No_Hash#>",
		"Addons_Raw_Package_Warning": "<#Addons_Raw_Package_Warning#>",
		"Addons_Raw_Queued": "<#Addons_Raw_Queued#>",
		"Addons_Raw_Remove_Ack": "<#Addons_Raw_Remove_Ack#>",
		"Addons_Raw_Remove_Warning": "<#Addons_Raw_Remove_Warning#>",
		"Addons_Raw_Unavailable": "<#Addons_Raw_Unavailable#>",
		"Addons_Raw_Unavailable_Text": "<#Addons_Raw_Unavailable_Text#>",
		"Addons_Raw_Warning": "<#Addons_Raw_Warning#>",
		"Addons_Reason": "<#Addons_Reason#>",
		"Addons_Reauth_Confirmed": "<#Addons_Reauth_Confirmed#>",
		"Addons_Reauth_No_Token": "<#Addons_Reauth_No_Token#>",
		"Addons_Reauth_Required": "<#Addons_Reauth_Required#>",
		"Addons_Recovery": "<#Addons_Recovery#>",
		"Addons_Recovery_About": "<#Addons_Recovery_About#>",
		"Addons_Refresh": "<#Addons_Refresh#>",
		"Addons_Refresh_Catalog": "<#Addons_Refresh_Catalog#>",
		"Addons_Refresh_Hours": "<#Addons_Refresh_Hours#>",
		"Addons_Refresh_Package_List": "<#Addons_Refresh_Package_List#>",
		"Addons_Reload": "<#Addons_Reload#>",
		"Addons_Remove": "<#Addons_Remove#>",
		"Addons_Remove_About": "<#Addons_Remove_About#>",
		"Addons_Remove_Delete": "<#Addons_Remove_Delete#>",
		"Addons_Remove_Entware": "<#Addons_Remove_Entware#>",
		"Addons_Remove_Entware_About": "<#Addons_Remove_Entware_About#>",
		"Addons_Remove_Entware_Files": "<#Addons_Remove_Entware_Files#>",
		"Addons_Remove_Entware_Keep_Default": "<#Addons_Remove_Entware_Keep_Default#>",
		"Addons_Remove_Entware_Rules": "<#Addons_Remove_Entware_Rules#>",
		"Addons_Remove_Files": "<#Addons_Remove_Files#>",
		"Addons_Remove_Keep": "<#Addons_Remove_Keep#>",
		"Addons_Remove_Keep_Default": "<#Addons_Remove_Keep_Default#>",
		"Addons_Remove_Rules": "<#Addons_Remove_Rules#>",
		"Addons_Remove_Service": "<#Addons_Remove_Service#>",
		"Addons_Remove_Title": "<#Addons_Remove_Title#>",
		"Addons_Remove_Unverified": "<#Addons_Remove_Unverified#>",
		"Addons_Repair": "<#Addons_Repair#>",
		"Addons_Repair_Entware": "<#Addons_Repair_Entware#>",
		"Addons_Repair_Entware_Help": "<#Addons_Repair_Entware_Help#>",
		"Addons_Request_Failed": "<#Addons_Request_Failed#>",
		"Addons_Requester": "<#Addons_Requester#>",
		"Addons_Rescan": "<#Addons_Rescan#>",
		"Addons_Reset_About": "<#Addons_Reset_About#>",
		"Addons_Reset_State": "<#Addons_Reset_State#>",
		"Addons_Restart": "<#Addons_Restart#>",
		"Addons_Restart_Impact": "<#Addons_Restart_Impact#>",
		"Addons_Restart_Required": "<#Addons_Restart_Required#>",
		"Addons_Result": "<#Addons_Result#>",
		"Addons_Resume_All": "<#Addons_Resume_All#>",
		"Addons_Resume_Confirm": "<#Addons_Resume_Confirm#>",
		"Addons_Retention": "<#Addons_Retention#>",
		"Addons_Retry": "<#Addons_Retry#>",
		"Addons_Retry_Queued": "<#Addons_Retry_Queued#>",
		"Addons_Retry_Unavailable": "<#Addons_Retry_Unavailable#>",
		"Addons_Reverse_Dependents": "<#Addons_Reverse_Dependents#>",
		"Addons_Review": "<#Addons_Review#>",
		"Addons_Review_About": "<#Addons_Review_About#>",
		"Addons_Review_Addon": "<#Addons_Review_Addon#>",
		"Addons_Review_All": "<#Addons_Review_All#>",
		"Addons_Review_All_Queued": "<#Addons_Review_All_Queued#>",
		"Addons_Review_All_Stopped": "<#Addons_Review_All_Stopped#>",
		"Addons_Review_Conflict": "<#Addons_Review_Conflict#>",
		"Addons_Review_Count": "<#Addons_Review_Count#>",
		"Addons_Review_Details": "<#Addons_Review_Details#>",
		"Addons_Review_Enable": "<#Addons_Review_Enable#>",
		"Addons_Review_Updates": "<#Addons_Review_Updates#>",
		"Addons_Reviewed": "<#Addons_Reviewed#>",
		"Addons_Reviewed_By_Merlin": "<#Addons_Reviewed_By_Merlin#>",
		"Addons_Revocation": "<#Addons_Revocation#>",
		"Addons_Revocation_About": "<#Addons_Revocation_About#>",
		"Addons_Revocation_Acknowledged": "<#Addons_Revocation_Acknowledged#>",
		"Addons_Revocation_Count": "<#Addons_Revocation_Count#>",
		"Addons_Revocation_Inactive": "<#Addons_Revocation_Inactive#>",
		"Addons_Revocation_Manager_Down": "<#Addons_Revocation_Manager_Down#>",
		"Addons_Revocation_Stopped": "<#Addons_Revocation_Stopped#>",
		"Addons_Revocation_Title": "<#Addons_Revocation_Title#>",
		"Addons_Revocation_Warning": "<#Addons_Revocation_Warning#>",
		"Addons_Revoked": "<#Addons_Revoked#>",
		"Addons_Revoked_Impact": "<#Addons_Revoked_Impact#>",
		"Addons_Revoked_Lower": "<#Addons_Revoked_Lower#>",
		"Addons_Revoked_Reason": "<#Addons_Revoked_Reason#>",
		"Addons_Roll_Back": "<#Addons_Roll_Back#>",
		"Addons_Rollback_Failed": "<#Addons_Rollback_Failed#>",
		"Addons_Rollback_Failed_Impact": "<#Addons_Rollback_Failed_Impact#>",
		"Addons_Root_Warning": "<#Addons_Root_Warning#>",
		"Addons_Safe_Mode": "<#Addons_Safe_Mode#>",
		"Addons_Safe_Mode_Impact": "<#Addons_Safe_Mode_Impact#>",
		"Addons_Safe_Mode_Off": "<#Addons_Safe_Mode_Off#>",
		"Addons_Safe_Mode_On": "<#Addons_Safe_Mode_On#>",
		"Addons_Save_Updates": "<#Addons_Save_Updates#>",
		"Addons_Search_Addons": "<#Addons_Search_Addons#>",
		"Addons_Search_Installed": "<#Addons_Search_Installed#>",
		"Addons_Security": "<#Addons_Security#>",
		"Addons_Security_Check_Reload": "<#Addons_Security_Check_Reload#>",
		"Addons_Security_Lower": "<#Addons_Security_Lower#>",
		"Addons_Security_Update": "<#Addons_Security_Update#>",
		"Addons_Security_Updates": "<#Addons_Security_Updates#>",
		"Addons_Serial": "<#Addons_Serial#>",
		"Addons_Session_Expired": "<#Addons_Session_Expired#>",
		"Addons_Set_Up_Entware": "<#Addons_Set_Up_Entware#>",
		"Addons_Set_Up_New_Entware": "<#Addons_Set_Up_New_Entware#>",
		"Addons_Settings_Load_Error": "<#Addons_Settings_Load_Error#>",
		"Addons_Settings_Saved": "<#Addons_Settings_Saved#>",
		"Addons_Settings_Subtitle": "<#Addons_Settings_Subtitle#>",
		"Addons_Setup_Step_entware": "<#Addons_Setup_Step_entware#>",
		"Addons_Setup_Step_install": "<#Addons_Setup_Step_install#>",
		"Addons_Setup_Step_storage": "<#Addons_Setup_Step_storage#>",
		"Addons_Setup_Step_verify": "<#Addons_Setup_Step_verify#>",
		"Addons_Setup_Title": "<#Addons_Setup_Title#>",
		"Addons_Setup_Waiting": "<#Addons_Setup_Waiting#>",
		"Addons_Severity": "<#Addons_Severity#>",
		"Addons_Sign_In": "<#Addons_Sign_In#>",
		"Addons_Signed": "<#Addons_Signed#>",
		"Addons_Size": "<#Addons_Size#>",
		"Addons_Skip": "<#Addons_Skip#>",
		"Addons_Source": "<#Addons_Source#>",
		"Addons_Start": "<#Addons_Start#>",
		"Addons_Started": "<#Addons_Started#>",
		"Addons_Startup_Safe_Mode": "<#Addons_Startup_Safe_Mode#>",
		"Addons_State": "<#Addons_State#>",
		"Addons_Status": "<#Addons_Status#>",
		"Addons_Status_Region": "<#Addons_Status_Region#>",
		"Addons_Step": "<#Addons_Step#>",
		"Addons_Stop": "<#Addons_Stop#>",
		"Addons_Storage": "<#Addons_Storage#>",
		"Addons_Storage_Ack": "<#Addons_Storage_Ack#>",
		"Addons_Storage_Ack_Required": "<#Addons_Storage_Ack_Required#>",
		"Addons_Storage_Candidates": "<#Addons_Storage_Candidates#>",
		"Addons_Storage_Change_About": "<#Addons_Storage_Change_About#>",
		"Addons_Storage_Change_Unsupported": "<#Addons_Storage_Change_Unsupported#>",
		"Addons_Storage_Change_Warning": "<#Addons_Storage_Change_Warning#>",
		"Addons_Storage_Full_Impact": "<#Addons_Storage_Full_Impact#>",
		"Addons_Storage_Full_Reason": "<#Addons_Storage_Full_Reason#>",
		"Addons_Storage_Missing": "<#Addons_Storage_Missing#>",
		"Addons_Storage_Missing_Impact": "<#Addons_Storage_Missing_Impact#>",
		"Addons_Storage_Needed": "<#Addons_Storage_Needed#>",
		"Addons_Storage_Not_Eligible": "<#Addons_Storage_Not_Eligible#>",
		"Addons_Storage_Offline_Reason": "<#Addons_Storage_Offline_Reason#>",
		"Addons_Storage_Problem": "<#Addons_Storage_Problem#>",
		"Addons_Storage_Read_Only_Reason": "<#Addons_Storage_Read_Only_Reason#>",
		"Addons_Storage_Ready_Text": "<#Addons_Storage_Ready_Text#>",
		"Addons_Storage_Requires_Ext4": "<#Addons_Storage_Requires_Ext4#>",
		"Addons_System": "<#Addons_System#>",
		"Addons_Tab_Activity": "<#Addons_Tab_Activity#>",
		"Addons_Tab_Discover": "<#Addons_Tab_Discover#>",
		"Addons_Tab_Installed": "<#Addons_Tab_Installed#>",
		"Addons_Tab_Settings": "<#Addons_Tab_Settings#>",
		"Addons_Tab_Updates": "<#Addons_Tab_Updates#>",
		"Addons_Time": "<#Addons_Time#>",
		"Addons_Total": "<#Addons_Total#>",
		"Addons_Trust": "<#Addons_Trust#>",
		"Addons_Turn_Off": "<#Addons_Turn_Off#>",
		"Addons_Turn_Off_Advanced": "<#Addons_Turn_Off_Advanced#>",
		"Addons_Type_Allow": "<#Addons_Type_Allow#>",
		"Addons_Type_Delete": "<#Addons_Type_Delete#>",
		"Addons_Type_Remove_Entware": "<#Addons_Type_Remove_Entware#>",
		"Addons_Type_Reset": "<#Addons_Type_Reset#>",
		"Addons_Type_To_Confirm": "<#Addons_Type_To_Confirm#>",
		"Addons_Typed_Help": "<#Addons_Typed_Help#>",
		"Addons_Typed_Mismatch": "<#Addons_Typed_Mismatch#>",
		"Addons_Unknown": "<#Addons_Unknown#>",
		"Addons_Unknown_Permission": "<#Addons_Unknown_Permission#>",
		"Addons_Unknown_Permission_Block": "<#Addons_Unknown_Permission_Block#>",
		"Addons_Unknown_Permission_Desc": "<#Addons_Unknown_Permission_Desc#>",
		"Addons_Unknown_Trust": "<#Addons_Unknown_Trust#>",
		"Addons_Unknown_View": "<#Addons_Unknown_View#>",
		"Addons_Unmanage_External": "<#Addons_Unmanage_External#>",
		"Addons_Unverified_Entware": "<#Addons_Unverified_Entware#>",
		"Addons_Up_To_Date": "<#Addons_Up_To_Date#>",
		"Addons_Update": "<#Addons_Update#>",
		"Addons_Update_About": "<#Addons_Update_About#>",
		"Addons_Update_Ack": "<#Addons_Update_Ack#>",
		"Addons_Update_All": "<#Addons_Update_All#>",
		"Addons_Update_All_Confirm": "<#Addons_Update_All_Confirm#>",
		"Addons_Update_All_Stopped": "<#Addons_Update_All_Stopped#>",
		"Addons_Update_Queued": "<#Addons_Update_Queued#>",
		"Addons_Update_Settings": "<#Addons_Update_Settings#>",
		"Addons_Update_Step_1": "<#Addons_Update_Step_1#>",
		"Addons_Update_Step_2": "<#Addons_Update_Step_2#>",
		"Addons_Update_Step_3": "<#Addons_Update_Step_3#>",
		"Addons_Update_Step_4": "<#Addons_Update_Step_4#>",
		"Addons_Update_Title": "<#Addons_Update_Title#>",
		"Addons_Update_Version_Changed": "<#Addons_Update_Version_Changed#>",
		"Addons_Updated": "<#Addons_Updated#>",
		"Addons_Updates": "<#Addons_Updates#>",
		"Addons_Updates_Available": "<#Addons_Updates_Available#>",
		"Addons_Updates_Impact": "<#Addons_Updates_Impact#>",
		"Addons_Updates_Load_Error": "<#Addons_Updates_Load_Error#>",
		"Addons_Updates_Queued": "<#Addons_Updates_Queued#>",
		"Addons_Updates_Subtitle": "<#Addons_Updates_Subtitle#>",
		"Addons_Use_Existing": "<#Addons_Use_Existing#>",
		"Addons_User": "<#Addons_User#>",
		"Addons_Verify_Bootstrap": "<#Addons_Verify_Bootstrap#>",
		"Addons_Verify_Bootstrap_Text": "<#Addons_Verify_Bootstrap_Text#>",
		"Addons_Version": "<#Addons_Version#>",
		"Addons_View_Alert": "<#Addons_View_Alert#>",
		"Addons_View_Installed": "<#Addons_View_Installed#>",
		"Addons_View_Job": "<#Addons_View_Job#>",
		"Addons_WAN_Off": "<#Addons_WAN_Off#>",
		"Addons_WAN_On": "<#Addons_WAN_On#>",
		"Addons_WAN_Warning": "<#Addons_WAN_Warning#>",
		"Addons_What_Change_1": "<#Addons_What_Change_1#>",
		"Addons_What_Change_2": "<#Addons_What_Change_2#>",
		"Addons_What_Change_3": "<#Addons_What_Change_3#>",
		"Addons_What_Doesnt": "<#Addons_What_Doesnt#>",
		"Addons_What_Stops": "<#Addons_What_Stops#>",
		"Addons_What_Will_Change": "<#Addons_What_Will_Change#>",
		"Addons_What_Will_Happen": "<#Addons_What_Will_Happen#>",
		"Addons_Will_Keep": "<#Addons_Will_Keep#>",
		"Addons_Will_Remove": "<#Addons_Will_Remove#>",
		"Addons_Working": "<#Addons_Working#>",
		"Addons_Yes": "<#Addons_Yes#>"
	};

	function t(key, fallback) {
		var value = DICT[key];
		if (typeof value === "string" && value.indexOf("<#") !== 0 && value !== "") {
			return value;
		}
		return fallback || key;
	}

	var A = {
		booted: false,
		page: "discover",
		pageHook: "",
		route: { view: "default", params: {} },
		directLoad: true,
		state: null,
		pageData: null,
		jobData: null,
		stateAt: 0,
		pageAt: 0,
		stateError: null,
		pageError: null,
		offline: false,
		gated: false,
		sessionExpired: false,
		managerDown: false,
		stateFailures: 0,
		jobFailures: 0,
		stateInFlight: false,
		pageInFlight: false,
		pendingPage: false,
		jobInFlight: false,
		stateTimer: null,
		jobTimer: null,
		jobKeepTimer: null,
		jobKeepId: "",
		rendered: false,
		unknownView: false,
		banners: [],
		reauth: null,
		navDepth: 0,
		invoker: null,
		filters: { query: "", category: "all", compatible: true },
		setupDisk: "",
		installedFilter: "all",
		installedQuery: "",
		updatesExpanded: false,
		activityPage: 1,
		localSection: "overview",
		modal: null,
		busy: false
	};

	/* --------------------------------------------------------------------- */
	/* DOM helpers                                                           */
	/* --------------------------------------------------------------------- */

	function byId(id) {
		return document.getElementById(id);
	}

	function el(tag, className, text) {
		var node = document.createElement(tag);
		if (className) {
			node.className = className;
		}
		if (text !== undefined && text !== null) {
			node.textContent = String(text);
		}
		return node;
	}

	function setText(node, text) {
		node.textContent = text === undefined || text === null ? "" : String(text);
		return node;
	}

	function clear(node) {
		while (node && node.firstChild) {
			node.removeChild(node.firstChild);
		}
		return node;
	}

	function append(parent, child) {
		if (child) {
			parent.appendChild(child);
		}
		return parent;
	}

	function bdi(text) {
		return el("bdi", "addons-bdi", text);
	}

	function codeText(text) {
		return el("span", "addons-code", text);
	}

	function isNode(value) {
		return value && typeof value === "object" && typeof value.nodeType === "number";
	}

	function nodeOrText(value) {
		if (isNode(value)) {
			return value;
		}
		return document.createTextNode(value === undefined || value === null ? "" : String(value));
	}

	function stack(children) {
		var node = el("div", "addons-stack");
		(children || []).forEach(function (child) {
			append(node, child);
		});
		return node;
	}

	function section(title, children) {
		var node = el("section", "addons-section");
		if (title) {
			append(node, el("h2", "", title));
		}
		(children || []).forEach(function (child) {
			append(node, child);
		});
		return node;
	}

	function paragraph(text, className) {
		return el("p", className || "", text);
	}

	function list(items, ordered) {
		var node = el(ordered ? "ol" : "ul", "addons-list");
		(items || []).forEach(function (item) {
			var li = el("li");
			append(li, nodeOrText(item));
			append(node, li);
		});
		return node;
	}

	function detailsBox(summary, content) {
		var details = el("details", "addons-details");
		append(details, el("summary", "", summary));
		append(details, nodeOrText(content));
		return details;
	}

	function actionButton(label, opts) {
		opts = opts || {};
		var button = el("button", "addons-btn" + (opts.className ? " " + opts.className : ""), label);
		button.type = "button";
		if (opts.id) {
			button.id = opts.id;
		}
		if (opts.disabled) {
			button.setAttribute("aria-disabled", "true");
			button.className += " is-disabled";
			if (opts.reason) {
				button.title = opts.reason;
			}
			button.addEventListener("click", function (event) {
				event.preventDefault();
				if (opts.reason) {
					announce(opts.reason);
				}
				if (opts.onDisabled) {
					opts.onDisabled();
				}
			});
		} else {
			button.addEventListener("click", function (event) {
				event.preventDefault();
				if (opts.onClick) {
					opts.onClick(event, button);
				}
			});
		}
		return button;
	}

	function linkButton(label, href, opts) {
		opts = opts || {};
		if (opts.disabled || !href) {
			var span = el("span", "addons-linkbtn" + (opts.className ? " " + opts.className : "") + " is-disabled", label);
			span.setAttribute("aria-disabled", "true");
			if (opts.reason) {
				span.title = opts.reason;
			}
			return span;
		}
		var link = el("a", "addons-linkbtn" + (opts.className ? " " + opts.className : ""), label);
		link.href = href;
		if (opts.external) {
			link.target = "_blank";
			link.rel = "noopener noreferrer";
		}
		if (opts.id) {
			link.id = opts.id;
		}
		if (opts.onClick) {
			link.addEventListener("click", opts.onClick);
		}
		return link;
	}

	function disabledReason(reason) {
		if (!reason) {
			return null;
		}
		return el("span", "addons-disabled-reason", reason);
	}

	function buttonRow(children, alignEnd) {
		var row = el("div", "addons-btn-row" + (alignEnd ? " is-end" : ""));
		(children || []).forEach(function (child) {
			append(row, child);
		});
		return row;
	}

	function inputField(label, input, help, error) {
		var wrap = el("div", "addons-field");
		var id = input.id || ("addons-field-" + Math.random().toString(36).substring(2, 9));
		input.id = id;
		var labelNode = el("label", "", label);
		labelNode.setAttribute("for", id);
		append(wrap, labelNode);
		append(wrap, input);
		if (help) {
			var helpNode = el("span", "addons-help", help);
			helpNode.id = id + "-help";
			append(wrap, helpNode);
			input.setAttribute("aria-describedby", helpNode.id);
		}
		if (error) {
			var errorNode = el("span", "addons-error", error);
			errorNode.id = id + "-error";
			append(wrap, errorNode);
			input.setAttribute("aria-describedby", input.getAttribute("aria-describedby") ? input.getAttribute("aria-describedby") + " " + errorNode.id : errorNode.id);
		}
		return wrap;
	}

	function checkbox(label, opts) {
		opts = opts || {};
		var wrap = el("label", "addons-check");
		var box = document.createElement("input");
		box.type = "checkbox";
		box.checked = opts.checked === true;
		if (opts.id) {
			box.id = opts.id;
		}
		append(wrap, box);
		append(wrap, el("span", "", label));
		return { wrap: wrap, input: box };
	}

	function pageHeader(title, subtitle, actions) {
		var wrap = el("div", "addons-stack");
		var head = el("div");
		var h1 = el("h1", "addons-page-title", title);
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(head, h1);
		if (subtitle) {
			append(head, paragraph(subtitle, "addons-page-subtitle"));
		}
		if (actions && actions.length) {
			append(head, buttonRow(actions));
		}
		append(wrap, head);
		return wrap;
	}

	function breadcrumb(items) {
		var nav = el("nav", "addons-breadcrumb");
		nav.setAttribute("aria-label", t("Addons_Breadcrumb", "Breadcrumb"));
		(items || []).forEach(function (item, index) {
			if (index > 0) {
				append(nav, el("span", "", "/"));
			}
			if (item.href) {
				var link = el("a", "", item.label);
				link.href = item.href;
				append(nav, link);
			} else {
				append(nav, el("span", "", item.label));
			}
		});
		return nav;
	}

	function emptyState(title, text, actions) {
		var box = el("div", "addons-empty");
		append(box, el("h2", "", title));
		if (text) {
			append(box, paragraph(text));
		}
		if (actions && actions.length) {
			append(box, buttonRow(actions));
		}
		return box;
	}

	function loadingState(text, count) {
		var wrap = el("div", "addons-stack");
		append(wrap, el("div", "addons-loading", text || t("Addons_Loading", "Loading...")));
		var grid = el("div", "addons-skeleton");
		for (var i = 0; i < (count || 6); i++) {
			append(grid, el("div", "addons-skeleton-card"));
		}
		append(wrap, grid);
		return wrap;
	}

	function errorState(text, retry) {
		var actions = [];
		if (retry) {
			actions.push(actionButton(t("Addons_Retry", "Retry"), { className: "is-primary", onClick: retry }));
		}
		return emptyState(t("Addons_Couldnt_Load", "We couldn't load this page"), text, actions);
	}

	/* --------------------------------------------------------------------- */
	/* Formatting                                                            */
	/* --------------------------------------------------------------------- */

	function number(value) {
		var parsed = typeof value === "number" ? value : parseFloat(value);
		return isFinite(parsed) ? parsed : 0;
	}

	function formatBytes(value) {
		var n = number(value);
		if (n <= 0) {
			return "";
		}
		var units = ["B", "KiB", "MiB", "GiB", "TiB"];
		var index = 0;
		while (n >= 1024 && index < units.length - 1) {
			n = n / 1024;
			index++;
		}
		var rounded = n >= 10 || index === 0 ? Math.round(n) : Math.round(n * 10) / 10;
		return rounded + " " + units[index];
	}

	function parseDate(value) {
		if (!value) {
			return null;
		}
		var date = new Date(value);
		return isNaN(date.getTime()) ? null : date;
	}

	function pad2(value) {
		return value < 10 ? "0" + value : String(value);
	}

	function formatTime(value) {
		var date = parseDate(value);
		if (!date) {
			return "";
		}
		return pad2(date.getHours()) + ":" + pad2(date.getMinutes());
	}

	function formatDateTime(value) {
		var date = parseDate(value);
		if (!date) {
			return "";
		}
		return date.getFullYear() + "-" + pad2(date.getMonth() + 1) + "-" + pad2(date.getDate()) + " " + pad2(date.getHours()) + ":" + pad2(date.getMinutes());
	}

	function formatDuration(startValue, endValue) {
		var start = parseDate(startValue);
		if (!start) {
			return "";
		}
		var end = parseDate(endValue) || new Date();
		var seconds = Math.max(0, Math.round((end.getTime() - start.getTime()) / 1000));
		var minutes = Math.floor(seconds / 60);
		var rest = seconds % 60;
		return minutes + ":" + pad2(rest);
	}

	function formatPercent(progress) {
		if (progress === undefined || progress === null || progress === "") {
			return "";
		}
		var value = number(progress);
		if (value > 0 && value <= 1) {
			value = value * 100;
		}
		value = Math.max(0, Math.min(100, Math.round(value)));
		return value + "%";
	}

	function cacheSuffix() {
		if (A.stateAt && (Date.now() - A.stateAt) > 60000) {
			return " - " + t("Addons_Cached", "cached");
		}
		return "";
	}

	function stateValue(value, fallback) {
		if (value === undefined || value === null || value === "") {
			return fallback || "unknown";
		}
		return String(value);
	}

	/* --------------------------------------------------------------------- */
	/* URL and routing                                                       */
	/* --------------------------------------------------------------------- */

	function copyParams(params, extra) {
		var out = {};
		Object.keys(params || {}).forEach(function (key) {
			out[key] = params[key];
		});
		Object.keys(extra || {}).forEach(function (key) {
			out[key] = extra[key];
		});
		return out;
	}

	function queryParams() {
		var params = {};
		var query = location.search ? location.search.substring(1) : "";
		if (!query) {
			return params;
		}
		query.split("&").forEach(function (part) {
			if (!part) {
				return;
			}
			var pieces = part.split("=");
			var key = decodeURIComponent(pieces[0] || "");
			var value = pieces.length > 1 ? decodeURIComponent(pieces.slice(1).join("=")) : "";
			if (key) {
				params[key] = value;
			}
		});
		return params;
	}

	function pageHookForRoute() {
		var view = A.route ? A.route.view : "default";
		if (A.page === "discover" && (view === "raw" || view === "raw-detail" || view === "raw-install")) {
			return PAGE_HOOKS.raw;
		}
		if (A.page === "installed" && (view === "detail" || view === "remove")) {
			return PAGE_HOOKS.detail;
		}
		if (A.page === "settings" && (view === "setup" || view === "adopt" || view === "conflict" || view === "storage" || view === "entware-remove")) {
			return PAGE_HOOKS.entware;
		}
		return PAGE_HOOKS[A.page] || "";
	}

	function pageUrl(page, view, params) {
		var base = PAGE_FILES[page] || PAGE_FILES.discover;
		var pairs = [];
		if (view && view !== "default") {
			pairs.push("view=" + encodeURIComponent(view));
		}
		Object.keys(params || {}).forEach(function (key) {
			var value = params[key];
			if (value === undefined || value === null || value === "" || value === "default") {
				return;
			}
			pairs.push(encodeURIComponent(key) + "=" + encodeURIComponent(String(value)));
		});
		return pairs.length ? base + "?" + pairs.join("&") : base;
	}

	function viewHref(view, params) {
		return pageUrl(A.page, view, params);
	}

	function crossHref(page, view, params) {
		return pageUrl(page, view, params);
	}

	function parseRoute() {
		var params = queryParams();
		var views = ALLOWED_VIEWS[A.page] || ["default"];
		var view = params.view || "default";
		A.unknownView = false;
		if (views.indexOf(view) === -1) {
			A.unknownView = params.view ? true : false;
			view = "default";
		}
		if (view === "setup" && params.step && !STEP_RE.test(params.step)) {
			A.unknownView = true;
		}
		var route = { view: view, params: params };
		if (params.section && SECTION_RE.test(params.section)) {
			A.localSection = params.section;
		} else {
			A.localSection = "overview";
		}
		return route;
	}

	function navigate(page, view, params, replace) {
		var targetPage = page || A.page;
		var url = pageUrl(targetPage, view, params);
		if (targetPage !== A.page) {
			location.href = url;
			return;
		}
		if (A.dirty) {
			confirmDiscard(function () {
				navigateNow(url, view, params, replace);
			});
			return;
		}
		navigateNow(url, view, params, replace);
	}

	function navigateNow(url, view, params, replace) {
		if (A.invoker === null && document.activeElement && document.activeElement !== document.body) {
			A.invoker = document.activeElement;
		}
		try {
			var state = { addons: true, page: A.page, view: view, params: params || {} };
			if (replace) {
				history.replaceState(state, "", url);
			} else {
				history.pushState(state, "", url);
				A.navDepth++;
			}
		} catch (e) {
			location.href = url;
			return;
		}
		A.route = parseRoute();
		A.dirty = false;
		A.banners = [];
		render(true);
		loadPage(false);
		focusView();
	}

	function closeView() {
		if (A.directLoad || A.navDepth <= 0) {
			navigate(A.page, "default", {}, true);
			return;
		}
		history.back();
	}

	function focusView() {
		var target = byId("addons-view-title") || byId("addons-main");
		if (!target) {
			return;
		}
		try {
			target.focus();
		} catch (e) {
			/* ignore */
		}
	}

	function restoreInvoker() {
		if (A.invoker && document.documentElement.contains(A.invoker) && typeof A.invoker.focus === "function") {
			try {
				A.invoker.focus();
			} catch (e) {
				/* ignore */
			}
		}
		A.invoker = null;
	}

	/* --------------------------------------------------------------------- */
	/* HTTP                                                                  */
	/* --------------------------------------------------------------------- */

	function safeHttpUrl(value) {
		var url = String(value || "");
		if (!/^https?:\/\//i.test(url)) {
			return "";
		}
		if (/^[a-z]+:\/\/[^/]*@/i.test(url)) {
			return "";
		}
		if (/[\u0000-\u0020]/.test(url)) {
			return "";
		}
		return url;
	}

	function isSecure() {
		return location.protocol === "https:";
	}

	function httpsUrl() {
		var href = location.href;
		if (href.substring(0, 5) === "http:") {
			return "https:" + href.substring(5);
		}
		return href;
	}

	function hookUrl(hook, extra) {
		/*
		 * The firmware appGet dispatcher only calls a hook written as
		 * name(args). api-contract.md writes the hooks without the call
		 * parentheses; keep the hook names exact and add the required
		 * firmware call syntax here.
		 */
		var arg = extra && extra.id ? String(extra.id) : "";
		if (hook === "addons_state" && !arg) {
			return "appGet.cgi?hook=addons_state()";
		}
		return "appGet.cgi?hook=" + encodeURIComponent(hook + "(" + arg + ")");
	}

	function unwrapHook(parsed, hook, extra) {
		if (!parsed || typeof parsed !== "object") {
			return parsed;
		}
		var keys = [];
		if (extra && extra.id) {
			keys.push(hook + "-" + extra.id);
		}
		keys.push(hook);
		for (var i = 0; i < keys.length; i++) {
			if (Object.prototype.hasOwnProperty.call(parsed, keys[i])) {
				return parsed[keys[i]];
			}
		}
		return parsed;
	}

	function looksLikeLogin(text, contentType) {
		if (contentType && /text\/html/i.test(contentType)) {
			return true;
		}
		if (!text) {
			return false;
		}
		var trimmed = text.replace(/^\s+/, "");
		return trimmed.charAt(0) === "<" || text.indexOf("Main_Login.asp") !== -1;
	}

	function onSessionExpired() {
		if (A.sessionExpired) {
			return;
		}
		A.sessionExpired = true;
		stopTimers();
		addBanner("session", "danger", t("Addons_Session_Expired", "Your session expired. Sign in again to continue."), {
			links: [{ label: t("Addons_Sign_In", "Sign in"), href: "Main_Login.asp" }]
		});
		renderBanners();
		renderJobPill();
	}

	function getJSON(hook, extra, callback) {
		if (A.sessionExpired) {
			callback({ error: "session" });
			return;
		}
		var xhr = new XMLHttpRequest();
		var done = false;
		function finish(result) {
			if (done) {
				return;
			}
			done = true;
			callback(result);
		}
		xhr.open("GET", hookUrl(hook, extra), true);
		xhr.timeout = 20000;
		xhr.setRequestHeader("Accept", "application/json");
		xhr.addEventListener("readystatechange", function () {
			if (xhr.readyState !== 4) {
				return;
			}
			var text = xhr.responseText || "";
			var contentType = xhr.getResponseHeader("Content-Type") || "";
			if (looksLikeLogin(text, contentType)) {
				onSessionExpired();
				finish({ error: "session" });
				return;
			}
			if (xhr.status === 401 || xhr.status === 403) {
				if (xhr.status === 401) {
					onSessionExpired();
				}
				finish({ error: "auth", status: xhr.status });
				return;
			}
			var parsed = null;
			try {
				parsed = JSON.parse(text);
			} catch (e) {
				parsed = null;
			}
			if (xhr.status < 200 || xhr.status >= 300) {
				if (parsed && parsed.error) {
					finish({ error: "api", code: parsed.error.code || "", message: parsed.error.message || "", status: xhr.status });
				} else {
					finish({ error: "http", status: xhr.status });
				}
				return;
			}
			if (parsed === null) {
				finish({ error: "parse" });
				return;
			}
			var hookData = unwrapHook(parsed, hook, extra);
			if (hookData && hookData.error && hookData.error.code) {
				finish({ error: "api", code: hookData.error.code, message: hookData.error.message || "", status: xhr.status });
				return;
			}
			finish({ data: hookData });
		});
		xhr.addEventListener("error", function () {
			finish({ error: "network" });
		});
		xhr.addEventListener("timeout", function () {
			finish({ error: "timeout" });
		});
		xhr.send();
	}

	function canMutate() {
		if (!isSecure()) {
			return { ok: false, reason: t("Addons_HTTPS_Required", "Open the router UI over HTTPS to install, update, or remove software.") };
		}
		if (!A.state) {
			return { ok: false, reason: t("Addons_Checking_Status", "Checking status...") };
		}
		if (A.sessionExpired) {
			return { ok: false, reason: t("Addons_Session_Expired", "Your session expired. Sign in again to continue.") };
		}
		if (A.managerDown) {
			return { ok: false, reason: t("Addons_Manager_Unavailable_Reason", "The add-on manager isn't responding.") };
		}
		if (A.state.manager.state === "unavailable" || A.state.manager.state === "restarting") {
			return { ok: false, reason: t("Addons_Manager_Unavailable_Reason", "The add-on manager isn't responding.") };
		}
		if (!A.state.capabilities || A.state.capabilities.mutations !== true) {
			return { ok: false, reason: t("Addons_Mutations_Unavailable", "Changes aren't available on this router or session.") };
		}
		if (!A.state.csrf) {
			return { ok: false, reason: t("Addons_Security_Check_Reload", "Security check failed. Reload the page.") };
		}
		return { ok: true, reason: "" };
	}

	function postJSON(url, body, callback) {
		if (!isSecure()) {
			callback({ ok: false, error: { code: "E_PERMISSION", message: t("Addons_HTTPS_Required", "Open the router UI over HTTPS to install, update, or remove software.") } });
			return;
		}
		var csrf = A.state && A.state.csrf ? A.state.csrf : "";
		if (!csrf) {
			callback({ ok: false, error: { code: "E_CSRF", message: t("Addons_Security_Check_Reload", "Security check failed. Reload the page.") } });
			return;
		}
		var xhr = new XMLHttpRequest();
		var done = false;
		function finish(result) {
			if (done) {
				return;
			}
			done = true;
			callback(result);
		}
		xhr.open("POST", url, true);
		xhr.timeout = 30000;
		xhr.setRequestHeader("Content-Type", "application/json");
		xhr.setRequestHeader("X-Addons-CSRF", csrf);
		xhr.setRequestHeader("Accept", "application/json");
		xhr.addEventListener("readystatechange", function () {
			if (xhr.readyState !== 4) {
				return;
			}
			var text = xhr.responseText || "";
			var contentType = xhr.getResponseHeader("Content-Type") || "";
			if (looksLikeLogin(text, contentType)) {
				onSessionExpired();
				finish({ ok: false, error: { code: "E_AUTH", message: t("Addons_Session_Expired", "Your session expired. Sign in again to continue.") } });
				return;
			}
			var payload = null;
			try {
				payload = JSON.parse(text);
			} catch (e) {
				finish({ ok: false, error: { code: "E_INVALID", message: t("Addons_Invalid_Response", "The router returned an invalid response.") }, status: xhr.status });
				return;
			}
			if (xhr.status === 401 || xhr.status === 403) {
				if (payload && payload.error && payload.error.code === "E_AUTH") {
					onSessionExpired();
				}
				finish({ ok: false, error: payload && payload.error ? payload.error : { code: "E_AUTH", message: "" }, status: xhr.status });
				return;
			}
			if (payload && payload.ok === true) {
				finish({ ok: true, data: payload.data || {}, request_id: payload.request_id || "" });
				return;
			}
			finish({ ok: false, error: payload && payload.error ? payload.error : { code: "E_INVALID", message: "" }, status: xhr.status });
		});
		xhr.addEventListener("error", function () {
			finish({ ok: false, error: { code: "E_TIMEOUT", message: t("Addons_Network_Error", "The router couldn't be reached.") } });
		});
		xhr.addEventListener("timeout", function () {
			finish({ ok: false, error: { code: "E_TIMEOUT", message: t("Addons_Network_Error", "The router couldn't be reached.") } });
		});
		xhr.send(JSON.stringify(body));
	}

	function newIdempotencyKey() {
		if (window.crypto && typeof window.crypto.randomUUID === "function") {
			return window.crypto.randomUUID();
		}
		var bytes = [];
		for (var i = 0; i < 16; i++) {
			bytes.push(Math.floor(Math.random() * 256));
		}
		return bytes.map(function (b) {
			return (b < 16 ? "0" : "") + b.toString(16);
		}).join("");
	}

	function sanitizeSettings(settings) {
		var clean = {};
		if (!settings || typeof settings !== "object") {
			return clean;
		}
		Object.keys(settings).forEach(function (key) {
			if (SETTINGS_KEYS.indexOf(key) === -1) {
				return;
			}
			var value = settings[key];
			if (key === "channel" && (value === "stable" || value === "beta")) {
				clean[key] = value;
			} else if (key === "auto_update" && (value === "off" || value === "security" || value === "all")) {
				clean[key] = value;
			} else if (key === "refresh_hours") {
				var hours = number(value);
				if (hours >= 1 && hours <= 168) {
					clean[key] = Math.round(hours);
				}
			} else if (key === "advanced" || key === "allow_wan_exposure" || key === "safe_mode") {
				if (value === true || value === false) {
					clean[key] = value;
				}
			}
		});
		return clean;
	}

	/*
	 * The only request-body builder. Unknown fields are dropped, and only the
	 * envelope documented in api-contract.md is emitted.
	 */
	function buildEnvelope(op, fields) {
		fields = fields || {};
		if (!MUTATION_OPS[op]) {
			throw new Error("unsupported op");
		}
		var envelope = { op: op };
		if (op === "reauth") {
			envelope.password = String(fields.password || "");
			return envelope;
		}
		["id", "version", "idempotency_key", "reauth_token", "name", "ipk_sha256"].forEach(function (key) {
			if (fields[key] !== undefined && fields[key] !== null && fields[key] !== "") {
				envelope[key] = String(fields[key]);
			}
		});
		if (fields.purge === true || fields.purge === false) {
			envelope.purge = fields.purge;
		}
		if (fields.consent && typeof fields.consent === "object") {
			envelope.consent = {
				permissions_hash: String(fields.consent.permissions_hash || ""),
				manifest_hash: String(fields.consent.manifest_hash || ""),
				typed: String(fields.consent.typed || ""),
				accepted: fields.consent.accepted === true
			};
		}
		if (op === "settings.set") {
			envelope.settings = sanitizeSettings(fields.settings);
		}
		return envelope;
	}

	function errorTitle(error) {
		var code = error && error.code ? error.code : "E_INVALID";
		return ERROR_TITLES[code] || t("Addons_Request_Failed", "The request didn't finish");
	}

	function showMutationError(error, requestId) {
		var title = errorTitle(error);
		var details = el("div");
		append(details, el("span", "", title));
		if (error && error.message) {
			append(details, el("span", "", " "));
			append(details, bdi(error.message));
		}
		var extra = el("div");
		if (error && error.code) {
			append(extra, codeText(error.code));
		}
		if (requestId) {
			append(extra, el("span", "", " "));
			append(extra, codeText(requestId));
		}
		var banner = addBanner("mutation-error", "danger", details, {
			details: extra,
			links: errorLinks(error)
		});
		renderBanners();
		if (error && error.code === "E_AUTH") {
			onSessionExpired();
		}
		if (error && error.code === "E_CSRF") {
			addBanner("csrf", "danger", t("Addons_Security_Check_Reload", "Security check failed. Reload the page."), {
				links: [{ label: t("Addons_Reload", "Reload"), href: location.href }]
			});
			renderBanners();
		}
		return banner;
	}

	function errorLinks(error) {
		var code = error && error.code ? error.code : "";
		if (code === "E_BUSY" || code === "E_INTERRUPTED" || code === "E_ROLLBACK_FAILED") {
			return [{ label: t("Addons_Open_Activity", "Open Activity"), href: crossHref("activity", "default", {}) }];
		}
		if (code === "E_NO_ENTWARE" || code === "E_CLOCK") {
			return [{ label: t("Addons_Set_Up_Entware", "Set up Entware"), href: crossHref("settings", "setup", {}) }];
		}
		if (code === "E_STORAGE_OFFLINE" || code === "E_STORAGE" || code === "E_DISK_FULL" || code === "E_JFFS") {
			return [{ label: t("Addons_Open_Recovery", "Open recovery"), href: crossHref("settings", "recovery", {}) }];
		}
		if (code === "E_INDEX_EXPIRED" || code === "E_SIGNATURE" || code === "E_HASH") {
			return [{ label: t("Addons_Open_Settings", "Open Settings"), href: crossHref("settings", "default", {}) }];
		}
		if (code === "E_REVOKED") {
			return [{ label: t("Addons_View_Installed", "View Installed"), href: crossHref("installed", "revocation", {}) }];
		}
		return [];
	}

	function setBusy(button, busy, busyLabel) {
		if (!button) {
			return;
		}
		if (busy) {
			button.setAttribute("aria-disabled", "true");
			button.className += " is-disabled";
			button.setAttribute("data-addons-label", button.textContent);
			setText(button, busyLabel || t("Addons_Working", "Working..."));
		} else {
			button.removeAttribute("aria-disabled");
			button.className = button.className.replace(/\s*is-disabled/g, "");
			if (button.getAttribute("data-addons-label")) {
				setText(button, button.getAttribute("data-addons-label"));
			}
		}
	}

	function submitOperation(op, fields, opts) {
		opts = opts || {};
		var gate = canMutate();
		if (!gate.ok) {
			addBanner("mutation-gate", "warning", gate.reason);
			renderBanners();
			if (opts.onError) {
				opts.onError({ code: "E_PERMISSION", message: gate.reason });
			}
			return;
		}
		var body;
		try {
			body = buildEnvelope(op, fields);
		} catch (e) {
			showMutationError({ code: "E_INVALID", message: t("Addons_Invalid_Request", "That request wasn't valid.") }, "");
			return;
		}
		if (opts.button) {
			setBusy(opts.button, true);
		}
		postJSON("addons.cgi", body, function (result) {
			if (opts.button) {
				setBusy(opts.button, false);
			}
			if (!result.ok) {
				showMutationError(result.error, result.request_id);
				if (opts.onError) {
					opts.onError(result.error);
				}
				return;
			}
			handleMutationSuccess(op, fields, result.data || {}, opts);
		});
	}

	function handleMutationSuccess(op, fields, data, opts) {
		A.banners = A.banners.filter(function (banner) {
			return banner.key !== "mutation-error" && banner.key !== "csrf" && banner.key !== "mutation-gate";
		});
		if (data.job_id) {
			A.state = A.state || {};
			A.state.job = {
				id: data.job_id,
				state: data.state || "queued",
				operation: op,
				addon_id: fields.id || "",
				version: fields.version || "",
				step: "queued",
				progress: 0,
				cancel_safe: true
			};
			addBanner("queued", "info", t("Addons_Queued_Close", "Queued. Jobs continue if you close this page."), {
				links: [{ label: t("Addons_View_Job", "View job"), href: crossHref("activity", "job", { job: data.job_id }) }]
			});
			scheduleJob(true);
		} else if (op === "settings.set") {
			addBanner("saved", "success", t("Addons_Settings_Saved", "Settings saved."));
		} else {
			addBanner("done", "success", t("Addons_Done", "Done."));
		}
		renderBanners();
		renderJobPill();
		if (opts.onSuccess) {
			opts.onSuccess(data);
		}
		setTimeout(function () {
			loadState(false);
			loadPage(false);
			renderBanners();
		}, 400);
	}

	/* --------------------------------------------------------------------- */
	/* Re-authentication and consent                                         */
	/* --------------------------------------------------------------------- */

	function reauthToken() {
		if (!A.reauth || !A.reauth.token) {
			return "";
		}
		if ((Date.now() - A.reauth.at) > 5 * 60 * 1000) {
			A.reauth = null;
			return "";
		}
		return A.reauth.token;
	}

	function reauthAge() {
		if (!A.reauth || !A.reauth.at) {
			return "";
		}
		var seconds = Math.max(0, Math.round((Date.now() - A.reauth.at) / 1000));
		if (seconds < 60) {
			return t("Addons_Confirmed_Just_Now", "Confirmed just now");
		}
		return t("Addons_Confirmed_Ago", "Confirmed") + " " + Math.round(seconds / 60) + " " + t("Addons_Minutes_Ago", "min ago");
	}

	function doReauth(password, onSuccess, onError) {
		var gate = canMutate();
		if (!isSecure()) {
			var message = t("Addons_HTTPS_Password", "Password confirmation requires HTTPS. Open the router UI over HTTPS or use the command line.");
			addBanner("reauth-http", "danger", message);
			renderBanners();
			if (onError) {
				onError({ code: "E_PERMISSION", message: message });
			}
			return;
		}
		if (!gate.ok) {
			addBanner("reauth-gate", "warning", gate.reason);
			renderBanners();
			if (onError) {
				onError({ code: "E_PERMISSION", message: gate.reason });
			}
			return;
		}
		if (!password) {
			if (onError) {
				onError({ code: "E_INVALID", message: t("Addons_Password_Required", "Enter your router password.") });
			}
			return;
		}
		var body;
		try {
			body = buildEnvelope("reauth", { password: password });
		} catch (e) {
			body = null;
		}
		if (!body) {
			if (onError) {
				onError({ code: "E_INVALID", message: t("Addons_Invalid_Request", "That request wasn't valid.") });
			}
			return;
		}
		postJSON("addons.cgi", body, function (result) {
			if (!result.ok) {
				showMutationError(result.error, result.request_id);
				if (onError) {
					onError(result.error);
				}
				return;
			}
			var token = result.data.reauth_token || result.data.token || "";
			if (!token) {
				showMutationError({ code: "E_AUTH", message: t("Addons_Reauth_No_Token", "Password confirmation didn't return a token.") }, result.request_id);
				if (onError) {
					onError({ code: "E_AUTH", message: "" });
				}
				return;
			}
			A.reauth = { token: token, at: Date.now() };
			announce(reauthAge());
			if (onSuccess) {
				onSuccess(token);
			}
		});
	}

	function consentGate(opts) {
		opts = opts || {};
		var wrap = el("div", "addons-consent-box" + (opts.danger ? " is-danger" : ""));
		var errorSummary = el("div", "addons-msg is-danger");
		errorSummary.style.display = "none";
		errorSummary.setAttribute("role", "alert");
		errorSummary.tabIndex = -1;
		append(wrap, errorSummary);

		var ack = checkbox(opts.ackLabel || t("Addons_Consent_Ack", "I understand this add-on runs third-party code with these permissions."), {
			checked: false,
			id: "addons-consent-ack"
		});
		if (opts.ackRequired !== false) {
			append(wrap, ack.wrap);
		}

		var typedInput = null;
		if (opts.typed) {
			typedInput = document.createElement("input");
			typedInput.type = "text";
			typedInput.className = "addons-input";
			typedInput.autocomplete = "off";
			typedInput.autocapitalize = "off";
			typedInput.spellcheck = false;
			typedInput.setAttribute("aria-describedby", "addons-typed-help");
			var typedWrap = el("div", "addons-field");
			var typedLabel = el("label", "", t("Addons_Type_To_Confirm", "Type the confirmation exactly as shown") + ": ");
			append(typedLabel, el("code", "addons-typed", opts.typed));
			typedLabel.setAttribute("for", "addons-typed-input");
			typedInput.id = "addons-typed-input";
			append(typedWrap, typedLabel);
			append(typedWrap, typedInput);
			var typedHelp = el("span", "addons-help", t("Addons_Typed_Help", "The confirmation is not translated and is case-insensitive."));
			typedHelp.id = "addons-typed-help";
			append(typedWrap, typedHelp);
			append(wrap, typedWrap);
		}

		var passwordInput = null;
		var reauthStatus = null;
		var reauthButton = null;
		if (opts.reauth) {
			passwordInput = document.createElement("input");
			passwordInput.type = "password";
			passwordInput.className = "addons-input";
			passwordInput.autocomplete = "off";
			passwordInput.autocapitalize = "off";
			passwordInput.spellcheck = false;
			var passwordWrap = inputField(
				t("Addons_Password_Reauth", "Router password (re-authentication required)"),
				passwordInput,
				t("Addons_Password_Never_Stored", "The password is not stored and is only sent over HTTPS.")
			);
			if (!isSecure()) {
				passwordInput.disabled = true;
			}
			if (!opts.forceReauth) {
				reauthButton = actionButton(t("Addons_Confirm_Password", "Confirm password"), {
					onClick: function (event, button) {
						doReauth(passwordInput.value, function () {
							passwordInput.value = "";
							if (reauthStatus) {
								setText(reauthStatus, reauthAge());
								reauthStatus.style.display = "";
							}
							announce(t("Addons_Reauth_Confirmed", "Password confirmed."));
						}, function (error) {
							if (error && error.message) {
								errorSummary.textContent = error.message;
								errorSummary.style.display = "";
							}
							passwordInput.value = "";
						});
					}
				});
				append(passwordWrap, reauthButton);
				reauthStatus = el("span", "addons-help", reauthToken() ? reauthAge() : "");
				if (!reauthToken()) {
					reauthStatus.style.display = "none";
				}
				append(passwordWrap, reauthStatus);
			} else {
				append(passwordWrap, el("span", "addons-help", t("Addons_Fresh_Reauth", "This operation always requires a fresh password confirmation.")));
			}
			if (!isSecure()) {
				append(passwordWrap, el("span", "addons-error", t("Addons_HTTPS_Password", "Password confirmation requires HTTPS. Open the router UI over HTTPS or use the command line.")));
			}
			append(wrap, passwordWrap);
		}

		var submit = actionButton(opts.submitLabel || t("Addons_Continue", "Continue"), {
			className: opts.danger ? "is-danger-solid" : "is-primary",
			onClick: function () {
				errorSummary.style.display = "none";
				var missing = [];
				if (opts.ackRequired !== false && !ack.input.checked) {
					missing.push(t("Addons_Consent_Required", "Acknowledge the review before continuing."));
				}
				if (!isSecure()) {
					missing.push(t("Addons_HTTPS_Required", "Open the router UI over HTTPS to install, update, or remove software."));
				}
				var gate = canMutate();
				if (!gate.ok) {
					missing.push(gate.reason);
				}
				if (opts.typed && typedInput.value.trim().toUpperCase() !== opts.typed.toUpperCase()) {
					missing.push(t("Addons_Typed_Mismatch", "The confirmation phrase didn't match."));
					typedInput.value = "";
				}
				if (opts.reauth && passwordInput && !passwordInput.disabled && (opts.forceReauth || !reauthToken()) && !passwordInput.value) {
					missing.push(t("Addons_Reauth_Required", "Confirm your password before continuing."));
				}
				if (missing.length) {
					clear(errorSummary);
					append(errorSummary, list(missing));
					errorSummary.style.display = "";
					errorSummary.focus && errorSummary.focus();
					return;
				}
				var token = opts.reauth ? (opts.forceReauth ? "" : reauthToken()) : "";
				var finish = function (reauthValue) {
					opts.onSubmit({
						permissions_hash: opts.permissionsHash || "",
						manifest_hash: opts.manifestHash || "",
						typed: opts.typed ? opts.typed : "",
						accepted: ack.input.checked === true
					}, reauthValue || "");
				};
				if (opts.reauth && opts.forceReauth) {
					doReauth(passwordInput.value, function (fresh) {
						passwordInput.value = "";
						finish(fresh);
					}, function (error) {
						if (error && error.message) {
							errorSummary.textContent = error.message;
							errorSummary.style.display = "";
						}
					});
					return;
				}
				if (opts.reauth && !token && passwordInput && passwordInput.value) {
					doReauth(passwordInput.value, function (fresh) {
						passwordInput.value = "";
						finish(fresh);
					}, function (error) {
						if (error && error.message) {
							errorSummary.textContent = error.message;
							errorSummary.style.display = "";
						}
					});
					return;
				}
				finish(token);
			}
		});
		append(wrap, buttonRow([submit], true));
		return { node: wrap, submit: submit, ack: ack.input, typed: typedInput, password: passwordInput };
	}

	function consentNeedsStepUp(permissions) {
		return (permissions || []).some(function (perm) {
			return perm && (perm.consent === "step_up" || perm.risk === "high" || perm.risk === "critical" || perm.id === "root" || (perm.id === "network.open_port" && perm.params && perm.params.scope === "wan"));
		});
	}

	function permissionRisk(perm) {
		var risk = perm && perm.risk ? String(perm.risk) : "medium";
		return ["low", "medium", "high", "critical"].indexOf(risk) === -1 ? "medium" : risk;
	}

	function permissionLabel(perm) {
		var id = perm && perm.id ? String(perm.id) : "";
		var known = PERMISSION_LABELS[id];
		if (known) {
			return { label: known[0], desc: known[1] };
		}
		return {
			label: t("Addons_Unknown_Permission", "Unknown permission"),
			desc: t("Addons_Unknown_Permission_Desc", "This permission isn't known to this firmware build. It blocks the install.")
		};
	}

	function permissionScope(perm) {
		var params = perm && perm.params ? perm.params : {};
		var parts = [];
		if (params.protocol) {
			parts.push(String(params.protocol).toUpperCase());
		}
		if (params.port) {
			parts.push(String(params.port));
		}
		if (params.scope) {
			parts.push(String(params.scope));
		}
		if (params.host) {
			parts.push(String(params.host));
		}
		if (params.name) {
			parts.push(String(params.name));
		}
		if (params.type) {
			parts.push(String(params.type));
		}
		if (params.value) {
			parts.push(String(params.value));
		}
		if (params.ttl) {
			parts.push("TTL " + String(params.ttl));
		}
		if (params.path) {
			parts.push(String(params.path));
		}
		if (params.min_free_mb) {
			parts.push(String(params.min_free_mb) + " MiB free");
		}
		if (params.run_as) {
			parts.push("run as " + String(params.run_as));
		}
		return parts.join(", ");
	}

	function permissionList(permissions) {
		var wrap = el("div");
		if (!permissions || !permissions.length) {
			append(wrap, paragraph(t("Addons_No_Permission_Data", "This catalog response doesn't include the permission list."), "addons-muted"));
			return wrap;
		}
		permissions.forEach(function (perm) {
			var risk = permissionRisk(perm);
			var label = permissionLabel(perm);
			var box = el("div", "addons-perm is-" + risk);
			append(box, el("span", "addons-perm-title", label.label));
			var scope = permissionScope(perm);
			if (scope) {
				append(box, el("span", "addons-perm-scope", scope));
			}
			append(box, el("span", "addons-perm-desc", label.desc));
			if (perm.purpose) {
				append(box, el("span", "addons-perm-scope", String(perm.purpose)));
			}
			if (!PERMISSION_LABELS[perm.id]) {
				append(box, detailsBox(t("Addons_Details", "Details"), codeText(String(perm.id || ""))));
			}
			append(wrap, box);
		});
		return wrap;
	}

	/* --------------------------------------------------------------------- */
	/* State normalization                                                   */
	/* --------------------------------------------------------------------- */

	function normalizeSettings(raw) {
		raw = raw || {};
		return {
			channel: raw.channel === "beta" ? "beta" : "stable",
			auto_update: raw.auto_update === "all" || raw.auto_update === "off" ? raw.auto_update : "security",
			advanced: raw.advanced === true,
			allow_wan_exposure: raw.allow_wan_exposure === true,
			safe_mode: raw.safe_mode === true,
			refresh_hours: raw.refresh_hours === undefined ? 24 : number(raw.refresh_hours)
		};
	}

	function normalizeJob(raw) {
		if (!raw || typeof raw !== "object") {
			return null;
		}
		return {
			id: String(raw.id || ""),
			operation: String(raw.operation || ""),
			addon_id: String(raw.addon_id || ""),
			addon_name: String(raw.addon_name || ""),
			version: String(raw.version || ""),
			state: String(raw.state || "unknown"),
			step: String(raw.step || ""),
			progress: raw.progress === undefined ? null : number(raw.progress),
			cancel_safe: raw.cancel_safe === true,
			error: raw.error || null,
			started: raw.started || "",
			updated: raw.updated || "",
			requester: String(raw.requester || "")
		};
	}

	function normalizeState(raw) {
		raw = raw || {};
		var manager = raw.manager || {};
		var storage = raw.storage || {};
		var entware = raw.entware || {};
		var catalog = raw.catalog || {};
		var updates = raw.updates || {};
		var addons = raw.addons || {};
		var settings = raw.settings || {};
		var capabilities = raw.capabilities || {};
		return {
			manager: {
				state: String(manager.state || "unknown"),
				version: String(manager.version || ""),
				uptime: manager.uptime === undefined ? null : number(manager.uptime),
				cli_instructions: typeof manager.cli_instructions === "string" ? manager.cli_instructions : ""
			},
			storage: {
				state: String(storage.state || "unknown"),
				root: String(storage.root || ""),
				free_bytes: storage.free_bytes === undefined ? null : number(storage.free_bytes),
				total_bytes: storage.total_bytes === undefined ? null : number(storage.total_bytes),
				reason: typeof storage.reason === "string" ? storage.reason : ""
			},
			entware: {
				state: String(entware.state || "unknown"),
				version: String(entware.version || ""),
				indicators: Array.isArray(entware.indicators) ? entware.indicators : [],
				downloadmaster_url: typeof entware.downloadmaster_url === "string" ? entware.downloadmaster_url : ""
			},
			catalog: {
				state: String(catalog.state || "unknown"),
				serial: catalog.serial === undefined ? null : number(catalog.serial),
				generated: String(catalog.generated || ""),
				last_checked: String(catalog.last_checked || "")
			},
			updates: {
				count: number(updates.count),
				security: number(updates.security)
			},
			addons: {
				installed: number(addons.installed),
				needs_review: number(addons.needs_review),
				revoked: number(addons.revoked),
				critical_revoked: number(addons.critical_revoked)
			},
			job: normalizeJob(raw.job),
			settings: normalizeSettings(settings),
			csrf: typeof raw.csrf === "string" ? raw.csrf : "",
			capabilities: {
				mutations: capabilities.mutations === true,
				raw: capabilities.raw === true
			},
			time: String(raw.time || "")
		};
	}

	function trustLevel(raw) {
		if (raw && typeof raw === "object") {
			return String(raw.level || "");
		}
		return String(raw || "");
	}

	function normalizeCatalogAddon(raw) {
		raw = raw || {};
		return {
			id: String(raw.id || ""),
			name: String(raw.name || raw.id || ""),
			summary: String(raw.summary || ""),
			description: String(raw.description || ""),
			trust: trustLevel(raw.trust),
			category: String(raw.category || ""),
			version: String(raw.version || ""),
			installed: raw.installed === true,
			compatible: raw.compatible !== false,
			revoked: raw.revoked === true,
			external: raw.external === true,
			managed: raw.managed !== false,
			state: String(raw.state || ""),
			autostart: raw.autostart === true,
			size: raw.size === undefined ? null : number(raw.size),
			publisher: String(raw.publisher || ""),
			license: String(raw.license || ""),
			reviewed: String(raw.reviewed || ""),
			source: typeof raw.source === "string" ? raw.source : "",
			ui: raw.ui || null,
			permissions: Array.isArray(raw.permissions) ? raw.permissions : [],
			permissions_hash: String(raw.permissions_hash || ""),
			manifest_hash: String(raw.manifest_hash || ""),
			requires_step_up: raw.requires_step_up === true,
			dependencies: Array.isArray(raw.dependencies) ? raw.dependencies : [],
			changelog: String(raw.changelog || ""),
			firewall: raw.firewall || null,
			dns: raw.dns || null,
			config_schema: Array.isArray(raw.config_schema) ? raw.config_schema : [],
			config: raw.config || {},
			logs: raw.logs || "",
			data_path: String(raw.data_path || ""),
			data_size: raw.data_size === undefined ? null : number(raw.data_size),
			dependents: Array.isArray(raw.dependents) ? raw.dependents : [],
			revocation: raw.revocation || null,
			review: raw.review || null,
			installed_at: String(raw.installed_at || ""),
			service: raw.service || null
		};
	}

	function normalizeCatalogDetail(raw) {
		raw = raw || {};
		var addonRaw = raw.addon || raw.addons || {};
		var versionRaw = raw.version || {};
		var addon = normalizeCatalogAddon(addonRaw);
		addon.version = String(versionRaw.version || addonRaw.version || "");
		addon.size = versionRaw.size === undefined ? addon.size : number(versionRaw.size);
		addon.permissions = Array.isArray(versionRaw.permissions) ? versionRaw.permissions : addon.permissions;
		addon.changelog = String(versionRaw.changelog || addonRaw.changelog || addon.changelog || "");
		addon.dependencies = Array.isArray(versionRaw.dependencies) ? versionRaw.dependencies : (Array.isArray(addonRaw.dependencies) ? addonRaw.dependencies : []);
		addon.config_schema = Array.isArray(versionRaw.config_schema) ? versionRaw.config_schema : (Array.isArray(addonRaw.config_schema) ? addonRaw.config_schema : []);
		addon.firewall = versionRaw.firewall || addonRaw.firewall || null;
		addon.dns = versionRaw.dns || addonRaw.dns || null;
		addon.service = versionRaw.service || addonRaw.service || null;
		addon.hooks = versionRaw.hooks || addonRaw.hooks || null;
		addon.breaking = versionRaw.breaking === true;
		addon.manual_update = versionRaw.manual_update === true;
		addon.security = versionRaw.security === true;
		addon.released = String(versionRaw.released || "");
		addon.update_policy = String(versionRaw.update_policy || "");
		addon.icon = addonRaw.icon || versionRaw.icon || addon.icon || null;
		addon.ui = addonRaw.ui || versionRaw.ui || addon.ui || null;
		addon.support = addonRaw.support || null;
		addon.source = addonRaw.source || versionRaw.source || addon.source || "";
		addon.license = addonRaw.license || versionRaw.license || addon.license || "";
		addon.requires_step_up = versionRaw.requires_step_up === true || consentNeedsStepUp(addon.permissions);
		addon.permissions_hash = String(raw.permissions_hash || versionRaw.permissions_hash || addonRaw.permissions_hash || addon.permissions_hash || "");
		addon.manifest_hash = String(raw.manifest_hash || versionRaw.manifest_hash || addonRaw.manifest_hash || addon.manifest_hash || "");
		addon.compatible = raw.compatible !== false && versionRaw.compatible !== false && addonRaw.compatible !== false;
		addon.revoked = raw.revoked === true || versionRaw.revoked === true || addonRaw.revoked === true;
		addon.installed = raw.installed === true || addonRaw.installed === true;
		addon.installed_version = String(raw.installed_version || addonRaw.installed_version || "");
		return {
			detail: addon,
			addon: addon,
			version: versionRaw,
			catalog: {
				serial: raw.serial === undefined ? null : number(raw.serial),
				stale: raw.stale === true,
				generated: String(raw.generated || "")
			},
			addons: []
		};
	}

	function normalizePackage(raw) {
		raw = raw || {};
		var installed = raw.state === "installed";
		var external = raw.external === true || (installed && raw.managed !== true);
		var managed = raw.managed === true || (raw.managed !== false && installed && !external);
		var size = raw.size;
		if (size === undefined) {
			size = raw.installed_size;
		}
		return {
			name: String(raw.name || ""),
			version: String(raw.version || ""),
			external: external,
			managed: managed,
			state: String(raw.state || ""),
			size: size === undefined ? null : number(size),
			installed_size: raw.installed_size === undefined ? null : number(raw.installed_size),
			ipk_sha256: /^[0-9a-f]{64}$/.test(String(raw.ipk_sha256 || "")) ? String(raw.ipk_sha256) : "",
			source: String(raw.source || ""),
			description: String(raw.description || ""),
			blocked: raw.blocked === true || raw.unsafe === true,
			blocked_reason: String(raw.blocked_reason || ""),
			init_scripts: raw.init_scripts === true,
			permissions: Array.isArray(raw.permissions) ? raw.permissions : []
		};
	}

	function normalizeRevocationFor(raw, id, version) {
		if (!raw) {
			return null;
		}
		var list = Array.isArray(raw) ? raw : (Array.isArray(raw.revocations) ? raw.revocations : null);
		if (list) {
			for (var i = 0; i < list.length; i++) {
				var item = list[i] || {};
				if (item.id !== id && item.addon_id !== id) {
					continue;
				}
				if (item.versions === undefined || (Array.isArray(item.versions) && (item.versions.indexOf(version) !== -1 || item.versions.indexOf("*") !== -1))) {
					return item;
				}
			}
			return null;
		}
		if (raw.id || raw.addon_id || raw.severity) {
			return raw;
		}
		return null;
	}

	function normalizeInstalledDetail(raw) {
		raw = raw || {};
		var base = raw.addon || raw.installed || {};
		var addon = normalizeCatalogAddon(base);
		addon.installed = true;
		var metadata = raw.version_metadata || base.version_metadata || null;
		if (metadata) {
			if (metadata.description) {
				addon.description = String(metadata.description);
			}
			if (Array.isArray(metadata.permissions)) {
				addon.permissions = metadata.permissions;
			}
			if (metadata.trust) {
				addon.trust = String(metadata.trust);
			}
			if (metadata.service) {
				addon.service = metadata.service;
			}
			if (metadata.changelog) {
				addon.changelog = String(metadata.changelog);
			}
			if (Array.isArray(metadata.dependencies)) {
				addon.dependencies = metadata.dependencies;
			}
			if (metadata.firewall) {
				addon.firewall = metadata.firewall;
			}
			if (metadata.dns) {
				addon.dns = metadata.dns;
			}
			if (metadata.size !== undefined) {
				addon.size = number(metadata.size);
			}
			if (Array.isArray(metadata.config_schema)) {
				addon.config_schema = metadata.config_schema;
			}
		}
		addon.config_schema = Array.isArray(raw.config_schema) ? raw.config_schema
			: (Array.isArray(base.config_schema) ? base.config_schema
				: (Array.isArray(addon.config_schema) ? addon.config_schema : []));
		addon.config = raw.config && typeof raw.config === "object" ? raw.config : (base.config || addon.config || {});
		addon.logs = raw.logs !== undefined ? raw.logs : (raw.log !== undefined ? raw.log : "");
		addon.revocation = normalizeRevocationFor(raw.revocation, addon.id, addon.version);
		addon.dependents = Array.isArray(raw.dependents) ? raw.dependents : (Array.isArray(base.dependents) ? base.dependents : []);
		addon.version_metadata = metadata;
		return {
			detail: addon,
			addon: addon,
			config_schema: addon.config_schema,
			config: addon.config,
			logs: addon.logs,
			revocation: addon.revocation,
			dependents: addon.dependents,
			version_metadata: metadata
		};
	}

	function normalizeEntwareCandidate(raw) {
		raw = raw || {};
		var mount = String(raw.mount || raw.path || "");
		var fs = String(raw.fs || raw.filesystem || "");
		var eligible = raw.eligible !== false;
		var reason = String(raw.reason || "");
		if (!eligible && !reason) {
			reason = fs && fs !== "ext4" ? t("Addons_Storage_Requires_Ext4", "Entware requires ext4.") : t("Addons_Storage_Not_Eligible", "Not eligible");
		}
		return {
			device: String(raw.device || ""),
			mount: mount,
			fs: fs,
			free_bytes: raw.free_bytes === undefined ? null : number(raw.free_bytes),
			eligible: eligible,
			reason: reason
		};
	}

	function normalizeEntwareData(raw) {
		raw = raw || {};
		var entware = raw.entware || {};
		var storage = raw.storage || {};
		var legacyInstalled = raw.installed === true;
		var dm = raw.downloadmaster === true || (raw.download_master && raw.download_master.conflict === true);
		var indicators = raw.indicators || (raw.download_master && raw.download_master.indicators) || [];
		var candidates = raw.candidates || raw.storage_candidates || [];
		var packageCount = entware.packages;
		if (packageCount === undefined) {
			packageCount = raw.package_count;
		}
		return {
			entware: {
				state: String(entware.state || (legacyInstalled ? "ready" : "not_set_up")),
				version: String(entware.version || raw.version || ""),
				packages: packageCount === undefined ? null : number(packageCount)
			},
			storage: {
				root: String(storage.root || ""),
				free_bytes: storage.free_bytes === undefined ? null : number(storage.free_bytes)
			},
			candidates: (Array.isArray(candidates) ? candidates : []).map(normalizeEntwareCandidate),
			downloadmaster: dm === true,
			indicators: Array.isArray(indicators) ? indicators : [],
			bootstrap: raw.bootstrap && typeof raw.bootstrap === "object" ? raw.bootstrap : {}
		};
	}

	function normalizeRawData(raw) {
		raw = raw || {};
		return {
			packages: (Array.isArray(raw.packages) ? raw.packages : []).map(normalizePackage)
		};
	}

	function normalizeCatalog(raw) {
		raw = raw || {};
		if (raw.addon && raw.version) {
			return normalizeCatalogDetail(raw);
		}
		return {
			catalog: raw.catalog || {},
			addons: (Array.isArray(raw.addons) ? raw.addons : []).map(normalizeCatalogAddon),
			packages: (Array.isArray(raw.packages) ? raw.packages : []).map(normalizePackage)
		};
	}

	function normalizeInstalled(raw) {
		raw = raw || {};
		return {
			addons: (Array.isArray(raw.addons) ? raw.addons : []).map(normalizeCatalogAddon),
			packages: (Array.isArray(raw.packages) ? raw.packages : []).map(normalizePackage)
		};
	}

	function normalizeUpdates(raw) {
		raw = raw || {};
		return {
			checked: String(raw.checked || ""),
			updates: (Array.isArray(raw.updates) ? raw.updates : []).map(function (item) {
				item = item || {};
				var delta = item.permission_deltas || item.permission_delta || item.permissions_delta || {};
				var added = item.permissions_added || delta.added || delta.permissions_added || [];
				var removed = item.permissions_removed || delta.removed || delta.permissions_removed || [];
				var unchanged = item.permissions_unchanged || delta.unchanged || delta.permissions_unchanged || [];
				var deps = item.dependency_changes || item.dependency_delta || {};
				var depsAdded = item.dependencies_added || deps.added || [];
				var depsRemoved = item.dependencies_removed || deps.removed || [];
				var depsUpgraded = item.dependencies_upgraded || deps.upgraded || deps.changed || [];
				var permissionsChanged = item.permissions_changed === true || added.length > 0 || removed.length > 0;
				return {
					id: String(item.id || ""),
					name: String(item.name || item.id || ""),
					current: String(item.current || ""),
					available: String(item.available || ""),
					security: item.security === true,
					breaking: item.breaking === true,
					manual: item.manual === true,
					permissions_changed: permissionsChanged,
					permissions_added: Array.isArray(added) ? added : [],
					permissions_removed: Array.isArray(removed) ? removed : [],
					permissions_unchanged: Array.isArray(unchanged) ? unchanged : [],
					dependencies_added: Array.isArray(depsAdded) ? depsAdded : [],
					dependencies_removed: Array.isArray(depsRemoved) ? depsRemoved : [],
					dependencies_upgraded: Array.isArray(depsUpgraded) ? depsUpgraded : [],
					disk_delta: item.disk_delta === undefined ? null : number(item.disk_delta),
					restart_required: item.restart_required === true,
					high_risk: item.high_risk === true,
					size: item.size === undefined ? null : number(item.size),
					download_size: item.download_size === undefined ? null : number(item.download_size),
					installed_size: item.installed_size === undefined ? null : number(item.installed_size),
					changelog: String(item.changelog || ""),
					requires_step_up: item.requires_step_up === true,
					permissions_hash: String(item.permissions_hash || ""),
					manifest_hash: String(item.manifest_hash || "")
				};
			})
		};
	}

	function normalizeJobData(raw) {
		raw = raw || {};
		return {
			job: normalizeJob(raw.job),
			log: raw.log || "",
			queue: Array.isArray(raw.queue) ? raw.queue : [],
			history: Array.isArray(raw.history) ? raw.history : []
		};
	}

	function normalizePage(raw, hook) {
		if (!raw || typeof raw !== "object") {
			return raw;
		}
		if (hook === PAGE_HOOKS.raw) {
			return normalizeRawData(raw);
		}
		if (hook === PAGE_HOOKS.detail) {
			return normalizeInstalledDetail(raw);
		}
		if (hook === PAGE_HOOKS.entware) {
			return normalizeEntwareData(raw);
		}
		if (A.page === "discover") {
			return normalizeCatalog(raw);
		}
		if (A.page === "installed") {
			return normalizeInstalled(raw);
		}
		if (A.page === "updates") {
			return normalizeUpdates(raw);
		}
		if (A.page === "activity") {
			return normalizeJobData(raw);
		}
		if (A.page === "settings") {
			return { settings: normalizeSettings(raw.settings || {}) };
		}
		return raw;
	}

	function catalogAddons() {
		return A.pageData && A.pageData.addons ? A.pageData.addons : [];
	}

	function installedAddons() {
		return A.pageData && A.pageData.addons ? A.pageData.addons : [];
	}

	function installedPackages() {
		return A.pageData && A.pageData.packages ? A.pageData.packages : [];
	}

	function updateItems() {
		return A.pageData && A.pageData.updates ? A.pageData.updates : [];
	}

	function settingsValues() {
		if (A.pageData && A.pageData.settings) {
			return A.pageData.settings;
		}
		return A.state ? A.state.settings : normalizeSettings({});
	}

	function detailAddon(id) {
		if (A.pageData && A.pageData.detail && (!id || A.pageData.detail.id === id)) {
			return A.pageData.detail;
		}
		return null;
	}

	function discoverDetail(id) {
		return detailAddon(id);
	}

	function pageEntware() {
		if (A.pageData && A.pageData.entware && A.pageData.candidates) {
			return A.pageData;
		}
		var s = A.state || normalizeState({});
		return normalizeEntwareData({
			entware: { state: s.entware.state, version: s.entware.version },
			storage: { root: s.storage.root, free_bytes: s.storage.free_bytes }
		});
	}

	function findById(list, id) {
		for (var i = 0; i < list.length; i++) {
			if (list[i].id === id) {
				return list[i];
			}
		}
		return null;
	}

	function findPackage(name) {
		var packages = installedPackages();
		for (var i = 0; i < packages.length; i++) {
			if (packages[i].name === name) {
				return packages[i];
			}
		}
		var raw = rawPackages();
		for (var j = 0; j < raw.length; j++) {
			if (raw[j].name === name) {
				return raw[j];
			}
		}
		return null;
	}

	function findUpdate(id) {
		return findById(updateItems(), id);
	}

	/* --------------------------------------------------------------------- */
	/* Banners, live regions, status strip, action cards                     */
	/* --------------------------------------------------------------------- */

	function addBanner(key, level, text, opts) {
		opts = opts || {};
		for (var i = 0; i < A.banners.length; i++) {
			if (A.banners[i].key === key) {
				A.banners[i].level = level || "info";
				A.banners[i].text = text;
				A.banners[i].links = opts.links || [];
				A.banners[i].details = opts.details || null;
				A.banners[i].dismissible = opts.dismissible === true;
				return A.banners[i];
			}
		}
		var banner = {
			key: key,
			level: level || "info",
			text: text,
			links: opts.links || [],
			details: opts.details || null,
			dismissible: opts.dismissible === true
		};
		A.banners.push(banner);
		return banner;
	}

	function dismissBanner(key) {
		A.banners = A.banners.filter(function (banner) {
			return banner.key !== key;
		});
		renderBanners();
	}

	function persistentBanners() {
		if (!isSecure()) {
			addBanner("http", "warning", t("Addons_HTTP_Read_Only", "Add-ons is read-only over HTTP. Over HTTPS you can install, update, or remove software."), {
				links: [{ label: t("Addons_Open_HTTPS", "Open the router UI over HTTPS"), href: httpsUrl() }]
			});
		}
		if (A.sessionExpired) {
			addBanner("session", "danger", t("Addons_Session_Expired", "Your session expired. Sign in again to continue."), {
				links: [{ label: t("Addons_Sign_In", "Sign in"), href: "Main_Login.asp" }]
			});
		}
		if (A.unknownView) {
			addBanner("unknown-view", "warning", t("Addons_Unknown_View", "That page isn't available."), {});
		}
		if (A.offline) {
			addBanner("offline", "warning", t("Addons_Offline_Cache", "The router couldn't reach the internet. Showing the last known data."), {});
		}
	}

	function renderBanners() {
		persistentBanners();
		var region = byId("addons-banner-region");
		if (!region) {
			return;
		}
		clear(region);
		A.banners.forEach(function (banner) {
			var box = el("div", "addons-banner is-" + banner.level);
			box.setAttribute("role", banner.level === "danger" ? "alert" : "status");
			var icon = banner.level === "danger" ? "!" : banner.level === "warning" ? "!" : banner.level === "success" ? "\u2713" : "i";
			append(box, el("span", "addons-banner-icon", icon));
			var text = el("div", "addons-banner-text");
			append(text, nodeOrText(banner.text));
			if (banner.links && banner.links.length) {
				var links = el("div", "addons-banner-links");
				banner.links.forEach(function (item) {
					if (item.external) {
						append(links, linkButton(item.label, item.href, { external: true, className: "is-small" }));
					} else {
						append(links, linkButton(item.label, item.href, { className: "is-small" }));
					}
				});
				append(text, links);
			}
			if (banner.details) {
				append(text, detailsBox(t("Addons_Details", "Details"), banner.details));
			}
			append(box, text);
			if (banner.dismissible) {
				append(box, actionButton(t("Addons_Dismiss", "Dismiss"), {
					className: "is-quiet is-small addons-banner-dismiss",
					onClick: function () {
						dismissBanner(banner.key);
					}
				}));
			}
			append(region, box);
		});
	}

	function announce(message) {
		var live = byId("addons-live");
		if (!live || !message) {
			return;
		}
		live.textContent = "";
		setTimeout(function () {
			live.textContent = message;
		}, 30);
	}

	function alertOnce(message) {
		var alert = byId("addons-alert");
		if (!alert || !message) {
			return;
		}
		alert.textContent = "";
		setTimeout(function () {
			alert.textContent = message;
		}, 30);
	}

	function statusSlot(label, value, href, level, aria) {
		var slot = el("div", "addons-status-slot" + (level ? " is-" + level : ""));
		var content = href ? el("a") : el("span");
		if (href) {
			content.href = href;
		}
		append(content, el("span", "addons-status-label", label));
		append(content, el("span", "addons-status-value", value));
		if (aria) {
			content.setAttribute("aria-label", aria);
		}
		append(slot, content);
		return slot;
	}

	function renderStatusStrip() {
		var region = byId("addons-status-strip");
		if (!region) {
			return;
		}
		clear(region);
		if (!A.state) {
			append(region, statusSlot(t("Addons_System", "System"), t("Addons_Checking_Status", "Checking status..."), "", "", t("Addons_Checking_Status", "Checking status...")));
			return;
		}
		var s = A.state;
		var suffix = cacheSuffix();
		var managerState = s.manager.state;
		var systemValue;
		var systemLevel = "ok";
		var systemHref = crossHref("settings", "default", {});
		if (managerState === "unavailable" || managerState === "restarting") {
			systemValue = t("Addons_Manager_Unavailable", "Manager unavailable");
			systemLevel = "danger";
			systemHref = crossHref("settings", "recovery", {});
		} else if (s.storage.state === "missing" || s.storage.state === "offline") {
			systemValue = t("Addons_Storage_Missing", "USB storage disconnected");
			systemLevel = "danger";
			systemHref = crossHref("settings", "recovery", {});
		} else if (s.entware.state === "ready") {
			systemValue = t("Addons_Entware_Ready", "Entware ready");
			if (s.storage.free_bytes) {
				systemValue += " - " + formatBytes(s.storage.free_bytes) + " " + t("Addons_Free", "free");
			}
		} else if (s.entware.state === "not_set_up") {
			systemValue = t("Addons_Entware_Not_Set_Up", "Entware not set up");
			systemLevel = "warn";
			systemHref = crossHref("settings", "setup", {});
		} else if (s.entware.state === "conflict") {
			systemValue = t("Addons_Entware_Conflict", "Download Master conflict");
			systemLevel = "danger";
			systemHref = crossHref("settings", "conflict", {});
		} else {
			systemValue = t("Addons_Limited_Mode", "Limited mode");
			systemLevel = "warn";
			systemHref = crossHref("settings", "recovery", {});
		}
		append(region, statusSlot(t("Addons_System", "System"), systemValue + suffix, systemHref, systemLevel, t("Addons_System", "System") + ": " + systemValue));

		var catalogValue;
		var catalogLevel = "ok";
		var catalogHref = crossHref("settings", "default", {});
		if (s.catalog.state === "fresh") {
			catalogValue = t("Addons_Catalog_Current", "Catalog current");
			if (s.catalog.last_checked) {
				catalogValue += " - " + formatTime(s.catalog.last_checked);
			}
		} else if (s.catalog.state === "stale") {
			catalogValue = t("Addons_Catalog_Stale", "Catalog is out of date");
			catalogLevel = "warn";
		} else if (s.catalog.state === "expired") {
			catalogValue = t("Addons_Catalog_Expired", "Catalog expired");
			catalogLevel = "danger";
		} else if (s.catalog.state === "invalid" || s.catalog.state === "clock_untrusted") {
			catalogValue = t("Addons_Catalog_Invalid", "Catalog can't be verified");
			catalogLevel = "danger";
		} else {
			catalogValue = t("Addons_Catalog_Unavailable", "Catalog unavailable");
			catalogLevel = "warn";
		}
		append(region, statusSlot(t("Addons_Catalog", "Catalog"), catalogValue + suffix, catalogHref, catalogLevel, t("Addons_Catalog", "Catalog") + ": " + catalogValue));

		var securityCount = s.addons.revoked + s.addons.needs_review;
		if (securityCount > 0) {
			var securityValue = "";
			if (s.addons.revoked) {
				securityValue += s.addons.revoked + " " + t("Addons_Revoked_Lower", "revoked");
			}
			if (s.addons.needs_review) {
				if (securityValue) {
					securityValue += " - ";
				}
				securityValue += s.addons.needs_review + " " + t("Addons_Need_Review", "need review");
			}
			var securityHref = s.addons.revoked ? crossHref("installed", "revocation", {}) : crossHref("installed", "review", {});
			append(region, statusSlot(t("Addons_Security", "Security"), securityValue, securityHref, s.addons.revoked ? "danger" : "warn", t("Addons_Security", "Security") + ": " + securityValue));
		}

		var updateValue = s.updates.count ? s.updates.count + " " + t("Addons_Updates_Available", "updates available") : t("Addons_Up_To_Date", "Up to date");
		if (s.updates.count && s.updates.security) {
			updateValue += " - " + s.updates.security + " " + t("Addons_Security_Lower", "security");
		}
		append(region, statusSlot(t("Addons_Updates", "Updates"), updateValue + suffix, crossHref("updates", "default", {}), s.updates.count ? "warn" : "ok", t("Addons_Updates", "Updates") + ": " + updateValue));

		if (s.settings.safe_mode) {
			var chipSlot = el("div", "addons-status-slot");
			var chipLink = el("a");
			chipLink.href = crossHref("settings", "safe-mode", {});
			append(chipLink, el("span", "addons-status-label", t("Addons_Safe_Mode", "Safe mode")));
			append(chipLink, el("span", "addons-status-value", t("Addons_Paused", "Paused")));
			append(chipSlot, chipLink);
			append(region, chipSlot);
		}
	}

	function actionCard(priority, title, impact, actionLabel, actionHref, detailsHref) {
		var card = el("article", "addons-action-card is-p" + priority);
		append(card, el("h3", "addons-action-title", title));
		append(card, el("p", "addons-action-impact", impact));
		var links = el("div", "addons-action-links");
		if (actionLabel && actionHref) {
			append(links, linkButton(actionLabel, actionHref, { className: "is-primary is-small" }));
		}
		if (detailsHref) {
			append(links, linkButton(t("Addons_Details", "Details"), detailsHref, { className: "is-quiet is-small" }));
		}
		append(card, links);
		return card;
	}

	function renderActionCards() {
		var region = byId("addons-actions");
		if (!region) {
			return;
		}
		clear(region);
		if (!A.state) {
			return;
		}
		var s = A.state;
		var cards = [];
		if (s.manager.state === "unavailable" || s.manager.state === "restarting") {
			cards.push({ p: 0, title: t("Addons_Manager_Unavailable", "Manager unavailable"), impact: t("Addons_Manager_Unavailable_Impact", "Installed add-ons may still be running. You can view the last known state but can't change anything here."), action: t("Addons_Open_Recovery", "Open recovery"), href: crossHref("settings", "recovery", {}), details: crossHref("activity", "default", {}) });
		}
		if (s.job && s.job.state === "rollback_failed") {
			cards.push({ p: 0, title: t("Addons_Rollback_Failed", "Rollback failed"), impact: t("Addons_Rollback_Failed_Impact", "Automatic recovery didn't finish. Don't retry. Export diagnostics and follow the recovery steps."), action: t("Addons_Open_Recovery", "Open recovery"), href: crossHref("settings", "recovery", {}), details: crossHref("activity", "job", { job: s.job.id }) });
		}
		if (s.addons.critical_revoked) {
			cards.push({ p: 0, title: t("Addons_Critical_Revocation", "A critical security notice is active"), impact: t("Addons_Critical_Revocation_Impact", "A revoked add-on was stopped. Review the notice before starting it again."), action: t("Addons_View_Alert", "View alert"), href: crossHref("installed", "revocation", {}), details: crossHref("installed", "default", {}) });
		}
		if (s.job && s.job.state === "interrupted") {
			cards.push({ p: 1, title: t("Addons_Job_Interrupted", "A job was interrupted"), impact: t("Addons_Job_Interrupted_Impact", "The router restarted before the job finished. Review the add-on before trying again."), action: t("Addons_View_Job", "View job"), href: crossHref("activity", "job", { job: s.job.id }), details: crossHref("settings", "recovery", {}) });
		}
		if (s.storage.state === "missing" || s.storage.state === "offline" || s.storage.state === "full" || s.storage.state === "read_only" || s.storage.state === "unsupported") {
			cards.push({ p: 1, title: t("Addons_Storage_Problem", "There's a storage problem"), impact: (s.storage.state === "missing" || s.storage.state === "offline") ? t("Addons_Storage_Missing_Impact", "Reconnect the USB drive that holds Entware.") : t("Addons_Storage_Full_Impact", "Free space on the USB drive or check that it is writable."), action: t("Addons_Check_Storage", "Check storage"), href: crossHref("settings", "storage", {}), details: crossHref("settings", "recovery", {}) });
		}
		if (s.entware.state === "conflict") {
			cards.push({ p: 1, title: t("Addons_Entware_Conflict", "Download Master conflict"), impact: t("Addons_Entware_Conflict_Impact", "Download Master is using the Entware folder. Add-ons can't install on this drive."), action: t("Addons_Review_Conflict", "Review conflict"), href: crossHref("settings", "conflict", {}), details: crossHref("settings", "setup", {}) });
		}
		if (s.entware.state === "degraded") {
			cards.push({ p: 1, title: t("Addons_Entware_Needs_Repair", "Entware needs repair"), impact: t("Addons_Repair_Entware_Help", "Repair checks the mount, permissions, manager directories, and package metadata. It doesn't remove packages."), action: t("Addons_Repair_Entware", "Repair Entware"), href: crossHref("settings", "recovery", {}), details: crossHref("settings", "default", {}) });
		}
		if (s.entware.state === "not_set_up") {
			cards.push({ p: 2, title: t("Addons_Entware_Not_Set_Up", "Entware not set up"), impact: t("Addons_Entware_Not_Set_Up_Impact", "Add-ons can't install anything until Entware is set up on USB storage."), action: t("Addons_Set_Up_Entware", "Set up Entware"), href: crossHref("settings", "setup", {}), details: crossHref("settings", "adopt", {}) });
		}
		if (s.addons.needs_review) {
			cards.push({ p: 2, title: s.addons.needs_review + " " + t("Addons_Addons_Need_Review", "add-ons need review"), impact: t("Addons_Need_Review_Impact", "The firmware changed the compatibility fingerprint. Add-ons are stopped until you review them."), action: t("Addons_Review", "Review"), href: crossHref("installed", "review", {}), details: crossHref("installed", "default", {}) });
		}
		if (s.addons.revoked && !s.addons.critical_revoked) {
			cards.push({ p: 2, title: s.addons.revoked + " " + t("Addons_Revoked_Lower", "revoked"), impact: t("Addons_Revoked_Impact", "A revoked version is installed. Update or remove it."), action: t("Addons_View_Alert", "View alert"), href: crossHref("installed", "revocation", {}), details: crossHref("installed", "default", {}) });
		}
		if (s.catalog.state === "expired" || s.catalog.state === "invalid" || s.catalog.state === "clock_untrusted") {
			cards.push({ p: 2, title: s.catalog.state === "clock_untrusted" ? t("Addons_Clock_Unsynchronized", "The router clock isn't set") : t("Addons_Catalog_Problem", "The catalog needs attention"), impact: s.catalog.state === "clock_untrusted" ? t("Addons_Clock_Impact", "New installs are paused until the clock syncs.") : t("Addons_Catalog_Problem_Impact", "Refresh the catalog before changing add-ons."), action: t("Addons_Open_Settings", "Open Settings"), href: crossHref("settings", "default", {}), details: crossHref("settings", "recovery", {}) });
		}
		if (s.storage.state === "low_space") {
			cards.push({ p: 3, title: t("Addons_Disk_Low", "Disk space is low"), impact: t("Addons_Disk_Low_Impact", "Free space before installing or updating add-ons."), action: t("Addons_Check_Storage", "Check storage"), href: crossHref("settings", "storage", {}), details: "" });
		}
		if (s.catalog.state === "stale") {
			cards.push({ p: 3, title: t("Addons_Catalog_Stale", "Catalog is out of date"), impact: t("Addons_Catalog_Stale_Impact", "Refresh the catalog to see current versions."), action: t("Addons_Open_Settings", "Open Settings"), href: crossHref("settings", "default", {}), details: "" });
		}
		if (s.updates.count) {
			cards.push({ p: 3, title: s.updates.count + " " + t("Addons_Updates_Available", "updates available"), impact: t("Addons_Updates_Impact", "Review security and add-on updates."), action: t("Addons_Review_Updates", "Review updates"), href: crossHref("updates", "default", {}), details: "" });
		}
		if (s.settings.safe_mode) {
			cards.push({ p: 3, title: t("Addons_Paused", "Paused"), impact: t("Addons_Safe_Mode_Impact", "Managed services are stopped. Resume when maintenance is complete."), action: t("Addons_Resume_All", "Resume all"), href: crossHref("settings", "safe-mode", {}), details: "" });
		}
		cards.sort(function (a, b) { return a.p - b.p; });
		var critical = cards.filter(function (card) { return card.p <= 1; });
		var rest = cards.filter(function (card) { return card.p > 1; });
		var shown = critical.concat(rest.slice(0, Math.max(0, 3 - critical.length)));
		shown.forEach(function (card) {
			append(region, actionCard(card.p, card.title, card.impact, card.action, card.href, card.details));
		});
		if (!shown.length) {
			region.style.display = "none";
		} else {
			region.style.display = "";
		}
	}

	/* --------------------------------------------------------------------- */
	/* Job pill                                                              */
	/* --------------------------------------------------------------------- */

	function activeJob() {
		if (A.jobData && A.jobData.job) {
			return A.jobData.job;
		}
		return A.state ? A.state.job : null;
	}

	function jobIsActive(job) {
		return job && (job.state === "queued" || job.state === "running" || job.state === "cancelling");
	}

	function renderJobPill() {
		var pill = byId("addons-job-pill");
		var job = activeJob();
		if (!job || !job.id) {
			if (pill) {
				pill.parentNode.removeChild(pill);
			}
			return;
		}
		if (!pill) {
			pill = el("div", "addons-job-pill");
			pill.id = "addons-job-pill";
			pill.setAttribute("role", "status");
			pill.setAttribute("aria-live", "polite");
			document.body.appendChild(pill);
		}
		clear(pill);
		var text = el("div", "addons-job-pill-text");
		var title = job.operation ? job.operation : t("Addons_Job", "Job");
		if (job.addon_name || job.addon_id) {
			title += ": " + (job.addon_name || job.addon_id);
		}
		if (job.version) {
			title += " " + job.version;
		}
		append(text, el("span", "addons-job-pill-title", title));
		var metaText = stateLabelForJob(job.state);
		if (job.step) {
			metaText += " - " + job.step;
		}
		if (A.managerDown) {
			metaText = t("Addons_Job_Unknown_Manager", "Job status unknown - manager unavailable");
		} else if (job.state === "cancelling") {
			metaText = t("Addons_Cancel_Requested", "Cancel requested");
		}
		append(text, el("span", "addons-job-pill-meta", metaText));
		append(pill, text);
		if (job.progress !== null && job.progress !== undefined && job.progress !== "") {
			var progress = el("div", "addons-progress");
			progress.setAttribute("role", "progressbar");
			progress.setAttribute("aria-valuemin", "0");
			progress.setAttribute("aria-valuemax", "100");
			progress.setAttribute("aria-valuenow", String(Math.round(number(job.progress) <= 1 ? number(job.progress) * 100 : number(job.progress))));
			var bar = el("span");
			bar.style.width = formatPercent(job.progress) || "0%";
			append(progress, bar);
			append(pill, progress);
		} else if (jobIsActive(job)) {
			var indeterminate = el("div", "addons-progress is-indeterminate");
			append(indeterminate, el("span"));
			append(pill, indeterminate);
		}
		var actions = el("div", "addons-btn-row");
		append(actions, linkButton(t("Addons_View_Job", "View job"), crossHref("activity", "job", { job: job.id }), { className: "is-small" }));
		if (A.managerDown) {
			append(actions, linkButton(t("Addons_Get_Help", "Get help"), crossHref("settings", "recovery", {}), { className: "is-small" }));
		}
		if (jobIsActive(job) && job.cancel_safe === true && !A.managerDown) {
			append(actions, actionButton(t("Addons_Cancel", "Cancel"), {
				className: "is-small is-danger",
				onClick: function (event, button) {
					setBusy(button, true, t("Addons_Cancel_Requested", "Cancel requested"));
					submitOperation("job.cancel", { id: job.id }, {
						onSuccess: function () {
							job.state = "cancelling";
							job.cancel_safe = false;
							renderJobPill();
							announce(t("Addons_Cancel_Requested", "Cancel requested"));
						},
						onError: function () {
							setBusy(button, false);
						}
					});
				}
			}));
		} else if (jobIsActive(job) && job.cancel_safe !== true) {
			append(actions, el("span", "addons-muted", t("Addons_Cancel_Unavailable", "Cancel unavailable after changes start.")));
		}
		if (!jobIsActive(job) && job.state !== "succeeded" && job.state !== "committed") {
			append(actions, actionButton(t("Addons_Dismiss", "Dismiss"), {
				className: "is-quiet is-small",
				onClick: function () {
					if (A.state) {
						A.state.job = null;
					}
					A.jobData = null;
					renderJobPill();
				}
			}));
		}
		append(pill, actions);
		if (job.state === "succeeded" || job.state === "committed") {
			if (A.jobKeepId !== job.id || !A.jobKeepTimer) {
				clearTimeout(A.jobKeepTimer);
				A.jobKeepId = job.id;
				A.jobKeepTimer = setTimeout(function () {
					if (A.state && A.state.job && A.state.job.id === job.id && (A.state.job.state === "succeeded" || A.state.job.state === "committed")) {
						A.state.job = null;
						A.jobKeepId = "";
						renderJobPill();
					}
				}, 30000);
			}
		} else {
			clearTimeout(A.jobKeepTimer);
			A.jobKeepTimer = null;
			A.jobKeepId = "";
		}
	}

	function stateLabelForJob(state) {
		return STATE_LABELS[state] || state || t("Addons_Unknown", "Unknown");
	}

	/* --------------------------------------------------------------------- */
	/* Main render                                                           */
	/* --------------------------------------------------------------------- */

	function render(force) {
		var main = byId("addons-main");
		if (!main) {
			return;
		}
		if (!force && A.rendered && main.contains(document.activeElement) && document.activeElement !== main) {
			refreshDynamic();
			return;
		}
		clear(main);
		var skip = el("a", "addons-skip", t("Addons_Skip", "Skip to Add-ons content"));
		skip.href = "#addons-main";
		append(main, skip);

		var status = el("div", "addons-status");
		status.id = "addons-status-strip";
		status.setAttribute("role", "group");
		status.setAttribute("aria-label", t("Addons_Status_Region", "Add-ons status"));
		append(main, status);

		var actions = el("div", "addons-actions");
		actions.id = "addons-actions";
		append(main, actions);

		var banners = el("div", "addons-banner-region");
		banners.id = "addons-banner-region";
		append(main, banners);

		var view = el("div", "addons-view");
		view.id = "addons-view";
		append(main, view);

		var live = el("div", "addons-sr-only");
		live.id = "addons-live";
		live.setAttribute("aria-live", "polite");
		live.setAttribute("aria-atomic", "true");
		append(main, live);

		var alert = el("div", "addons-sr-only");
		alert.id = "addons-alert";
		alert.setAttribute("role", "alert");
		append(main, alert);

		A.rendered = true;
		renderStatusStrip();
		renderActionCards();
		renderBanners();
		renderView();
		renderJobPill();
	}

	function refreshDynamic() {
		renderStatusStrip();
		renderActionCards();
		renderBanners();
		renderJobPill();
	}

	function viewHasFocus() {
		var view = byId("addons-view");
		return view && view.contains(document.activeElement);
	}

	function renderView() {
		var region = byId("addons-view");
		if (!region) {
			return;
		}
		clear(region);
		if (!A.state && !A.pageData) {
			append(region, loadingState(t("Addons_Loading", "Loading..."), 6));
			return;
		}
		if (A.page === "discover") {
			append(region, renderDiscover());
		} else if (A.page === "installed") {
			append(region, renderInstalled());
		} else if (A.page === "updates") {
			append(region, renderUpdates());
		} else if (A.page === "activity") {
			append(region, renderActivity());
		} else if (A.page === "settings") {
			append(region, renderSettings());
		}
	}

	/* --------------------------------------------------------------------- */
	/* Shared components used by views                                       */
	/* --------------------------------------------------------------------- */

	function addonIcon(addon) {
		var box = el("div", "addons-icon");
		var id = addon && addon.id ? String(addon.id) : "";
		var version = addon && addon.version ? String(addon.version) : "";
		if (ID_RE.test(id) && VERSION_RE.test(version)) {
			var img = document.createElement("img");
			img.alt = "";
			img.src = "addons_icon.cgi?id=" + encodeURIComponent(id) + "&v=" + encodeURIComponent(version);
			img.addEventListener("error", function () {
				clear(box);
				append(box, categoryIcon(addon.category));
			});
			append(box, img);
		} else {
			append(box, categoryIcon(addon ? addon.category : ""));
		}
		return box;
	}

	function categoryIcon(category) {
		var safe = CATEGORY_RE.test(category) ? category : "utilities";
		var icon = el("span", "addons-cat-icon addons-cat-" + safe, CATEGORY_ABBR[safe] || "A");
		icon.setAttribute("aria-hidden", "true");
		return icon;
	}

	function trustBadge(addon) {
		if (!addon) {
			return el("span");
		}
		if (addon.external) {
			return el("span", "addons-badge addons-badge-external", t("Addons_External_Locked", "External - locked"));
		}
		if (addon.revoked) {
			return el("span", "addons-badge addons-badge-revoked", t("Addons_Revoked", "Revoked"));
		}
		if (addon.trust === "verified") {
			return el("span", "addons-badge addons-badge-reviewed", t("Addons_Reviewed_By_Merlin", "Reviewed by Merlin"));
		}
		if (addon.trust === "community") {
			return el("span", "addons-badge addons-badge-reviewed", t("Addons_Signed", "Signed"));
		}
		if (addon.trust === "unverified") {
			return el("span", "addons-badge addons-badge-unverified", t("Addons_Unverified_Entware", "Unverified Entware package"));
		}
		return el("span", "addons-badge addons-badge-external", t("Addons_Unknown_Trust", "Unknown trust"));
	}

	function addonStateLabel(addon) {
		if (addon.external) {
			return { text: t("Addons_External_Not_Supervised", "External - not supervised"), cls: "addons-state-unknown" };
		}
		var state = addon.state || (addon.installed ? "installed" : "not_installed");
		var label = STATE_LABELS[state] || state;
		var cls = "addons-state-" + (STATE_LABELS[state] ? state : "unknown");
		return { text: label, cls: cls };
	}

	function stateNode(addon) {
		var state = addonStateLabel(addon);
		return el("span", "addons-state " + state.cls, state.text);
	}

	function metaList(items) {
		var listNode = el("ul", "addons-meta");
		(items || []).forEach(function (item) {
			if (!item || item[1] === undefined || item[1] === null || item[1] === "") {
				return;
			}
			var li = el("li");
			append(li, el("span", "", item[0] + ": "));
			if (isNode(item[1])) {
				append(li, item[1]);
			} else {
				append(li, bdi(String(item[1])));
			}
			append(listNode, li);
		});
		return listNode;
	}

	function table(headers, rows, caption) {
		var wrap = el("div", "addons-table-wrap");
		var tableNode = el("table", "addons-table");
		if (caption) {
			append(tableNode, el("caption", "", caption));
		}
		var thead = el("thead");
		var headRow = el("tr");
		headers.forEach(function (header) {
			var th = el("th", "", header);
			th.scope = "col";
			append(headRow, th);
		});
		append(thead, headRow);
		append(tableNode, thead);
		var tbody = el("tbody");
		rows.forEach(function (row) {
			var tr = el("tr");
			row.forEach(function (cell, index) {
				var td;
				if (isNode(cell) && cell.tagName === "TD") {
					td = cell;
					if (!td.getAttribute("data-label")) {
						td.setAttribute("data-label", headers[index] || "");
					}
				} else {
					td = el("td");
					td.setAttribute("data-label", headers[index] || "");
					append(td, nodeOrText(cell));
				}
				if (index === row.length - 1 && headers[index] === t("Addons_Actions", "Actions")) {
					td.className = "addons-cell-actions";
				}
				append(tr, td);
			});
			append(tbody, tr);
		});
		append(tableNode, tbody);
		append(wrap, tableNode);
		return wrap;
	}

	function pageErrorTitle(fallback) {
		if (A.pageError && A.pageError.code && ERROR_TITLES[A.pageError.code]) {
			return ERROR_TITLES[A.pageError.code];
		}
		if (A.pageError && A.pageError.message) {
			return A.pageError.message;
		}
		return fallback;
	}

	function pageTitleFor(route) {
		if (route.view === "detail" && route.params.id) {
			return route.params.id;
		}
		return "";
	}

	function updateDocumentTitle(name) {
		var tab = t("Addons_Tab_" + A.page.charAt(0).toUpperCase() + A.page.slice(1), "");
		var suffix = name ? name + " - " : "";
		document.title = suffix + t("Addons_Menu", "Add-ons") + (tab ? " - " + tab : "");
	}

	/* --------------------------------------------------------------------- */
	/* Discover                                                              */
	/* --------------------------------------------------------------------- */

	function renderDiscover() {
		var route = A.route;
		updateDocumentTitle(route.view === "detail" && route.params.id ? route.params.id : "");
		if ((route.view === "raw" || route.view === "raw-detail" || route.view === "raw-install") && A.pageHook !== PAGE_HOOKS.raw) {
			return loadingState(t("Addons_Loading_Raw", "Loading Entware packages..."), 3);
		}
		if ((route.view === "detail" || route.view === "install") && A.pageHook !== PAGE_HOOKS.discover) {
			return loadingState(t("Addons_Loading_Catalog", "Loading catalog..."), 3);
		}
		if (route.view === "default" && A.pageData && !A.pageData.addons && !A.pageError) {
			return loadingState(t("Addons_Loading_Catalog", "Loading catalog..."), 3);
		}
		if (!A.pageData && A.pageError) {
			return errorState(pageErrorTitle(t("Addons_Catalog_Load_Error", "We couldn't load the catalog. Check your internet connection and try again.")), function () { loadPage(true); });
		}
		if (!A.pageData) {
			return loadingState(t("Addons_Loading_Catalog", "Loading catalog..."), 6);
		}
		if (route.view === "detail") {
			return viewDiscoverDetail(route.params.id);
		}
		if (route.view === "install") {
			return viewInstallConsent(route.params.id, route.params.version);
		}
		if (route.view === "raw") {
			return viewRawBrowse();
		}
		if (route.view === "raw-detail") {
			return viewRawDetail(route.params.package);
		}
		if (route.view === "raw-install") {
			return viewRawConsent(route.params.package, route.params.version);
		}
		return viewDiscoverBrowse();
	}

	function viewDiscoverBrowse() {
		var wrap = el("div", "addons-stack");
		var gate = canMutate();
		var actions = [
			linkButton(t("Addons_Advanced_Packages", "Advanced Entware packages"), viewHref("raw", {}), { className: "is-small" }),
			actionButton(t("Addons_Refresh_Catalog", "Refresh catalog"), {
				className: "is-small",
				disabled: !gate.ok || A.busy,
				reason: gate.ok ? "" : gate.reason,
				onClick: function (event, button) {
					A.busy = true;
					setBusy(button, true);
					submitOperation("catalog.refresh", {}, {
						button: button,
						onSuccess: function () { A.busy = false; loadPage(true); },
						onError: function () { A.busy = false; }
					});
				}
			})
		];
		append(wrap, pageHeader(t("Addons_Menu", "Add-ons"), t("Addons_Discover_Subtitle", "Curated add-ons are reviewed by Merlin for source, permissions, and removal behavior."), actions));

		var catalogError = "";
		if (A.state && (A.state.catalog.state === "expired" || A.state.catalog.state === "invalid" || A.state.catalog.state === "clock_untrusted")) {
			catalogError = A.state.catalog.state === "clock_untrusted"
				? t("Addons_Clock_Impact", "New installs are paused until the clock syncs.")
				: t("Addons_Catalog_Problem_Impact", "Refresh the catalog before changing add-ons.");
			append(wrap, el("div", "addons-msg is-warning", catalogError));
		} else if (A.pageData.catalog && A.pageData.catalog.stale) {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_Catalog_Stale_Impact", "This catalog is stale. Refresh it to see current versions.")));
		}
		append(wrap, paragraph(t("Addons_Discover_Raw_Note", "Looking for raw Entware packages? Turn on advanced mode. They are not reviewed by Merlin."), "addons-muted"));

		var filterSection = el("section", "addons-section");
		var filterRow = el("div", "addons-btn-row");
		var search = document.createElement("input");
		search.type = "search";
		search.className = "addons-input";
		search.placeholder = t("Addons_Search_Addons", "Search add-ons...");
		search.value = A.filters.query;
		search.setAttribute("aria-label", t("Addons_Search_Addons", "Search add-ons..."));
		search.style.maxWidth = "320px";
		search.addEventListener("input", function () {
			A.filters.query = search.value;
			applyDiscoverFilters();
		});
		append(filterRow, search);
		var category = document.createElement("select");
		category.className = "addons-select";
		category.style.maxWidth = "220px";
		category.setAttribute("aria-label", t("Addons_Category", "Category"));
		["all", "media", "network", "storage", "security", "monitoring", "utilities", "development", "system"].forEach(function (value) {
			var option = document.createElement("option");
			option.value = value;
			option.textContent = value === "all" ? t("Addons_All_Categories", "All categories") : value.charAt(0).toUpperCase() + value.slice(1);
			category.appendChild(option);
		});
		category.value = A.filters.category;
		category.addEventListener("change", function () {
			A.filters.category = category.value;
			applyDiscoverFilters();
		});
		append(filterRow, category);
		var compatible = checkbox(t("Addons_Compatible_Only", "Compatible only"), { checked: A.filters.compatible, id: "addons-compatible-only" });
		compatible.input.addEventListener("change", function () {
			A.filters.compatible = compatible.input.checked;
			applyDiscoverFilters();
		});
		append(filterRow, compatible.wrap);
		append(filterSection, filterRow);
		append(wrap, filterSection);

		var addons = catalogAddons();
		if (!addons.length) {
			if (!A.state || A.state.catalog.state === "unavailable") {
				append(wrap, emptyState(t("Addons_Catalog_Not_Available", "The catalog isn't available"), t("Addons_Catalog_Unavailable_Text", "The manager doesn't have a verified catalog yet."), [
					linkButton(t("Addons_Open_Settings", "Open Settings"), crossHref("settings", "default", {}))
				]));
			} else {
				append(wrap, emptyState(t("Addons_No_Addons", "No add-ons are available"), t("Addons_No_Addons_Text", "The current catalog doesn't list any add-ons."), [
					actionButton(t("Addons_Retry", "Retry"), { onClick: function () { loadPage(true); } })
				]));
			}
			return wrap;
		}

		var grid = el("div", "addons-grid");
		grid.id = "addons-discover-grid";
		addons.forEach(function (addon) {
			append(grid, renderAddonCard(addon));
		});
		append(wrap, grid);
		var noResults = emptyState(t("Addons_No_Results", "No add-ons match these filters."), "", [
			actionButton(t("Addons_Clear_Filters", "Clear filters"), {
				onClick: function () {
					A.filters = { query: "", category: "all", compatible: true };
					render(true);
				}
			})
		]);
		noResults.id = "addons-no-results";
		noResults.style.display = "none";
		append(wrap, noResults);
		setTimeout(applyDiscoverFilters, 0);
		return wrap;
	}

	function applyDiscoverFilters() {
		var cards = document.querySelectorAll("#addons-discover-grid [data-addon-card]");
		var query = (A.filters.query || "").toLowerCase();
		var visible = 0;
		for (var i = 0; i < cards.length; i++) {
			var card = cards[i];
			var haystack = (card.getAttribute("data-name") + " " + card.getAttribute("data-summary") + " " + card.getAttribute("data-id")).toLowerCase();
			var category = card.getAttribute("data-category");
			var compatible = card.getAttribute("data-compatible") === "true";
			var show = (!query || haystack.indexOf(query) !== -1) &&
				(A.filters.category === "all" || category === A.filters.category) &&
				(!A.filters.compatible || compatible);
			card.style.display = show ? "" : "none";
			if (show) {
				visible++;
			}
		}
		var none = byId("addons-no-results");
		if (none) {
			none.style.display = visible ? "none" : "";
		}
	}

	function renderAddonCard(addon) {
		var card = el("article", "addons-card" + (addon.revoked ? " is-revoked" : ""));
		card.setAttribute("data-addon-card", "1");
		card.setAttribute("data-id", addon.id);
		card.setAttribute("data-name", addon.name);
		card.setAttribute("data-summary", addon.summary);
		card.setAttribute("data-category", addon.category);
		card.setAttribute("data-compatible", addon.compatible ? "true" : "false");
		var head = el("div", "addons-card-head");
		append(head, addonIcon(addon));
		var title = el("div", "addons-card-title");
		var h3 = el("h3");
		var detailLink = el("a", "addons-inline-link", addon.name);
		detailLink.href = viewHref("detail", { id: addon.id });
		append(h3, detailLink);
		append(title, h3);
		append(title, el("div", "addons-muted", addon.version ? "v" + addon.version : ""));
		append(head, title);
		append(card, head);
		append(card, el("p", "addons-card-summary", addon.summary || t("Addons_No_Summary", "No summary was provided.")));
		var badges = buttonRow([trustBadge(addon)]);
		if (!addon.compatible) {
			append(badges, el("span", "addons-badge addons-badge-review", t("Addons_Incompatible", "Incompatible")));
		}
		if (addon.revoked) {
			append(badges, el("span", "addons-badge addons-badge-revoked", t("Addons_Revoked", "Revoked")));
		}
		if (addon.category) {
			append(badges, el("span", "addons-chip", addon.category));
		}
		append(card, badges);
		var actions = el("div", "addons-card-actions");
		var reason = installReason(addon);
		if (addon.installed) {
			append(actions, linkButton(t("Addons_Manage", "Manage"), crossHref("installed", "detail", { id: addon.id }), { className: "is-primary is-small" }));
			if (A.state && A.state.updates.count) {
				append(actions, linkButton(t("Addons_Updates", "Updates"), crossHref("updates", "default", {}), { className: "is-small" }));
			}
		} else {
			append(actions, linkButton(t("Addons_Install", "Install"), viewHref("install", { id: addon.id, version: addon.version }), {
				className: "is-primary is-small",
				disabled: !!reason,
				reason: reason
			}));
		}
		append(actions, linkButton(t("Addons_Details", "Details"), viewHref("detail", { id: addon.id }), { className: "is-quiet is-small" }));
		if (reason) {
			append(card, disabledReason(reason));
		}
		append(card, actions);
		return card;
	}

	function installReason(addon) {
		var gate = canMutate();
		if (!gate.ok) {
			return gate.reason;
		}
		if (!addon.compatible) {
			return t("Addons_Incompatible_Reason", "Not compatible with this router's firmware or architecture.");
		}
		if (addon.revoked) {
			return t("Addons_Revoked_Reason", "This version was revoked. Update or remove it.");
		}
		if (A.state.storage.state === "missing" || A.state.storage.state === "offline") {
			return t("Addons_Storage_Offline_Reason", "Reconnect the USB drive that holds Entware.");
		}
		if (A.state.storage.state === "full") {
			return t("Addons_Storage_Full_Reason", "Free space on the USB drive first.");
		}
		if (A.state.storage.state === "read_only") {
			return t("Addons_Storage_Read_Only_Reason", "USB storage is read-only.");
		}
		if (A.state.entware.state === "not_set_up") {
			return t("Addons_Entware_Not_Set_Up_Reason", "Set up Entware before installing add-ons.");
		}
		if (A.state.entware.state === "conflict") {
			return t("Addons_Entware_Conflict_Reason", "Download Master is using the Entware folder. Remove it in USB Application first.");
		}
		if (A.state.entware.state !== "ready") {
			return t("Addons_Entware_Not_Ready", "Entware isn't ready. Repair it in Settings before installing add-ons.");
		}
		if (A.state.catalog.state === "expired" || A.state.catalog.state === "invalid") {
			return t("Addons_Catalog_Not_Usable", "Refresh the catalog before changing add-ons.");
		}
		if (A.state.catalog.state === "clock_untrusted") {
			return t("Addons_Clock_Impact", "New installs are paused until the clock syncs.");
		}
		return "";
	}

	function viewDiscoverDetail(id) {
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Discover", "Discover"), href: viewHref("default", {}) },
			{ label: t("Addons_Details", "Details") }
		]));
		if (!ID_RE.test(id)) {
			append(wrap, emptyState(t("Addons_Not_Found", "We couldn't find that item"), "", [linkButton(t("Addons_Back_To_Discover", "Back to Discover"), viewHref("default", {}))]));
			return wrap;
		}
		var addon = discoverDetail(id) || findById(catalogAddons(), id);
		if (!addon) {
			append(wrap, emptyState(t("Addons_Not_In_Catalog", "This add-on isn't in the current catalog."), "", [
				linkButton(t("Addons_Back_To_Discover", "Back to Discover"), viewHref("default", {})),
				actionButton(t("Addons_Refresh_Catalog", "Refresh catalog"), { onClick: function () { loadPage(true); } })
			]));
			return wrap;
		}
		updateDocumentTitle(addon.name);
		var head = el("div", "addons-card-head");
		append(head, addonIcon(addon));
		var title = el("div");
		var h1 = el("h1", "addons-page-title", addon.name);
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(title, h1);
		append(title, buttonRow([trustBadge(addon)]));
		append(head, title);
		append(wrap, head);
		append(wrap, paragraph(addon.summary, "addons-page-subtitle"));
		append(wrap, metaList([
			[t("Addons_Version", "Version"), addon.version],
			[t("Addons_Publisher", "Publisher"), addon.publisher],
			[t("Addons_Category", "Category"), addon.category],
			[t("Addons_License", "License"), addon.license],
			[t("Addons_Size", "Size"), addon.size ? formatBytes(addon.size) : ""],
			[t("Addons_Reviewed", "Reviewed"), addon.reviewed],
			[t("Addons_State", "State"), addon.installed ? t("Addons_Installed", "Installed") : t("Addons_Not_Installed", "Not installed")]
		]));
		if (!addon.compatible || addon.revoked) {
			append(wrap, el("div", "addons-msg is-danger", addon.revoked ? t("Addons_Revoked_Reason", "This version was revoked. Update or remove it.") : t("Addons_Incompatible_Reason", "Not compatible with this router's firmware or architecture.")));
		}
		var overview = section(t("Addons_Overview", "Overview"), [
			paragraph(addon.description || addon.summary || t("Addons_No_Description", "The catalog didn't include a description.")),
			el("h3", "", t("Addons_What_Will_Change", "What will change")),
			list([
				t("Addons_What_Change_1", "The add-on is installed in its own release directory on USB storage."),
				t("Addons_What_Change_2", "A manager-owned service, firewall, or DNS object is created only when the signed manifest declares it."),
				t("Addons_What_Change_3", "Existing add-on data is kept by default.")
			], true)
		]);
		append(wrap, overview);
		append(wrap, section(t("Addons_Permissions", "Permissions"), [permissionList(addon.permissions)]));
		var deps = addon.dependencies && addon.dependencies.length ? list(addon.dependencies.map(function (dep) {
			return (dep.name || dep.id || "") + (dep.version ? " " + dep.version : "");
		})) : paragraph(t("Addons_No_Dependencies", "No dependency details were provided."), "addons-muted");
		append(wrap, section(t("Addons_Dependencies", "Dependencies"), [deps]));
		append(wrap, section(t("Addons_Changelog", "Changelog"), [paragraph(addon.changelog || t("Addons_No_Changelog", "No changelog was provided."))]));
		if (addon.config_schema && addon.config_schema.length) {
			append(wrap, section(t("Addons_Configuration", "Configuration"), [
				list(addon.config_schema.map(function (field) {
					return String(field.label || field.key || t("Addons_Config_Field", "Setting"));
				}))
			]));
		}
		if (addon.source && safeHttpUrl(addon.source) && /^https:/i.test(addon.source)) {
			var sourceLink = el("a", "addons-inline-link", addon.source);
			sourceLink.href = addon.source;
			sourceLink.target = "_blank";
			sourceLink.rel = "noopener noreferrer";
			append(wrap, section(t("Addons_Source", "Source"), [paragraph(sourceLink)]));
		}
		var actions = [
			linkButton(t("Addons_Back", "Back"), viewHref("default", {}), { className: "is-quiet" })
		];
		if (addon.installed) {
			actions.push(linkButton(t("Addons_Manage", "Manage"), crossHref("installed", "detail", { id: addon.id }), { className: "is-primary" }));
			if (A.state && A.state.updates.count) {
				actions.push(linkButton(t("Addons_Review_Updates", "Review updates"), crossHref("updates", "default", {}), { className: "is-small" }));
			}
		} else {
			var reason = installReason(addon);
			actions.push(linkButton(t("Addons_Install", "Install"), viewHref("install", { id: addon.id, version: addon.version }), {
				className: "is-primary",
				disabled: !!reason,
				reason: reason
			}));
			if (reason) {
				append(wrap, disabledReason(reason));
			}
		}
		append(wrap, buttonRow(actions, true));
		return wrap;
	}

	function viewInstallConsent(id, version) {
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Discover", "Discover"), href: viewHref("default", {}) },
			{ label: t("Addons_Install", "Install") }
		]));
		if (!ID_RE.test(id)) {
			append(wrap, emptyState(t("Addons_Not_Found", "We couldn't find that item"), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
			return wrap;
		}
		var addon = discoverDetail(id) || findById(catalogAddons(), id);
		if (!addon) {
			append(wrap, emptyState(t("Addons_Not_In_Catalog", "This add-on isn't in the current catalog."), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
			return wrap;
		}
		var chosen = VERSION_RE.test(version || "") ? version : addon.version;
		var h1 = el("h1", "addons-page-title", t("Addons_Install_Title", "Install") + " " + addon.name + (chosen ? " " + chosen : ""));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		var head = el("div", "addons-card-head");
		append(head, addonIcon(addon));
		var headText = el("div");
		append(headText, h1);
		append(head, headText);
		append(wrap, head);
		append(wrap, paragraph(addon.summary || t("Addons_Install_About", "You're about to install this add-on. Review what it can access before continuing."), "addons-page-subtitle"));
		if (addon.description && addon.description !== addon.summary) {
			append(wrap, detailsBox(t("Addons_Description", "Description"), paragraph(addon.description, "addons-prewrap")));
		}
		append(wrap, metaList([
			[t("Addons_Trust", "Trust"), trustBadge(addon)],
			[t("Addons_Version", "Version"), chosen],
			[t("Addons_Size", "Size"), addon.size ? formatBytes(addon.size) : ""],
			[t("Addons_Category", "Category"), addon.category],
			[t("Addons_External_Interface", "External interface"), addon.ui && addon.ui.type === "external" ? t("Addons_Declared", "Declared") : ""]
		]));
		var permissions = addon.permissions || [];
		var unknown = permissions.some(function (perm) { return !PERMISSION_LABELS[perm.id]; });
		var stepUp = addon.requires_step_up || consentNeedsStepUp(permissions);
		var reason = installReason(addon);
		if (reason) {
			append(wrap, el("div", "addons-msg is-warning", reason));
		}
		if (unknown) {
			append(wrap, el("div", "addons-msg is-danger", t("Addons_Unknown_Permission_Block", "This add-on declares a permission this firmware doesn't know. The install is blocked.")));
		}
		append(wrap, section(t("Addons_What_Will_Happen", "What will happen"), [
			list([
				t("Addons_Install_Step_1", "Download the signed add-on and verify its hash and signature."),
				t("Addons_Install_Step_2", "Install the release into the Add-ons release directory on USB storage."),
				t("Addons_Install_Step_3", "Apply only the service, firewall, and DNS objects in the signed manifest."),
				t("Addons_Install_Step_4", "Keep existing Add-ons data by default.")
			], true)
		]));
		append(wrap, section(t("Addons_Permissions", "Permissions"), [permissionList(permissions)]));
		if (addon.changelog) {
			append(wrap, section(t("Addons_Changelog", "Changelog"), [paragraph(addon.changelog)]));
		}
		if (permissions.some(function (perm) { return perm && perm.id === "root"; })) {
			append(wrap, el("div", "addons-msg is-danger", t("Addons_Root_Warning", "This add-on's installer or service runs as root. A flaw in it could compromise the router. This is allowed only for reviewed catalog add-ons.")));
		}
		if (permissions.some(function (perm) { return perm && perm.id === "network.open_port" && perm.params && perm.params.scope === "wan"; })) {
			append(wrap, el("div", "addons-msg is-danger", t("Addons_WAN_Warning", "This add-on can be reached from the internet. Anyone who finds the port can attempt to connect. Only continue if you understand the risk.")));
		}
		var deps = addon.dependencies || [];
		append(wrap, section(t("Addons_Dependencies", "Dependencies"), [
			deps.length ? list(deps.map(function (dep) {
				return (dep.name || dep.id || "") + (dep.version ? " " + dep.version : "") + (dep.mode ? " (" + dep.mode + ")" : "");
			})) : paragraph(t("Addons_No_Dependencies", "No dependency details were provided."), "addons-muted")
		]));
		append(wrap, section(t("Addons_Retention", "Data retention"), [
			paragraph(addon.data_path ? t("Addons_Data_Kept_At", "Existing data is kept at this location:") : t("Addons_Data_Kept", "Existing Add-ons data is kept by default.")),
			addon.data_path ? paragraph(bdi(addon.data_path), "addons-prewrap addons-muted") : null
		]));
		if (addon.config_schema && addon.config_schema.length) {
			append(wrap, section(t("Addons_Configuration_After", "Configuration after install"), [
				list(addon.config_schema.map(function (field) {
					return String(field.label || field.key || t("Addons_Config_Field", "Setting"));
				}))
			]));
		}
		var firewall = addon.firewall || null;
		var dns = addon.dns || null;
		var preview = [];
		if (firewall && Array.isArray(firewall.rules) && firewall.rules.length) {
			firewall.rules.forEach(function (rule) {
				preview.push(t("Addons_Firewall", "Firewall") + ": " + String(rule.op || "") + " " + String(rule.protocol || "") + " " + String(rule.port || "") + " " + String(rule.family || "").toUpperCase());
			});
		}
		if (dns && Array.isArray(dns.records) && dns.records.length) {
			dns.records.forEach(function (record) {
				preview.push(t("Addons_DNS", "DNS") + ": " + String(record.name || "") + " " + String(record.type || "") + " " + String(record.value || ""));
			});
		}
		append(wrap, section(t("Addons_Firewall_DNS", "Firewall and DNS"), [
			preview.length ? list(preview) : paragraph(t("Addons_No_Firewall_DNS", "This add-on doesn't change firewall or DNS settings."), "addons-muted")
		]));
		var consent = consentGate({
			ackLabel: t("Addons_Install_Ack", "I understand this add-on runs third-party code with these permissions."),
			typed: (stepUp || unknown) ? "ALLOW" : "",
			reauth: stepUp,
			permissionsHash: addon.permissions_hash || "",
			manifestHash: addon.manifest_hash || "",
			submitLabel: t("Addons_Install", "Install"),
			onSubmit: function (consentValue, token) {
				if (reason || unknown) {
					announce(reason || t("Addons_Unknown_Permission_Block", "This add-on declares a permission this firmware doesn't know. The install is blocked."));
					return;
				}
				submitOperation("install", {
					id: addon.id,
					version: chosen,
					idempotency_key: newIdempotencyKey(),
					reauth_token: token,
					consent: consentValue
				}, {
					onSuccess: function () {
						announce(t("Addons_Install_Queued", "Install queued."));
					}
				});
			}
		});
		append(wrap, consent.node);
		append(wrap, buttonRow([linkButton(t("Addons_Cancel", "Cancel"), viewHref("detail", { id: addon.id }), { className: "is-quiet" })], true));
		return wrap;
	}

	/* --------------------------------------------------------------------- */
	/* Installed                                                             */
	/* --------------------------------------------------------------------- */

	function renderInstalled() {
		var route = A.route;
		updateDocumentTitle(route.view === "detail" && route.params.id ? route.params.id : "");
		if ((route.view === "detail" || route.view === "remove") && A.pageHook !== PAGE_HOOKS.detail) {
			return loadingState(t("Addons_Loading_Details", "Loading add-on details..."), 3);
		}
		if (!A.pageData && A.pageError) {
			return errorState(pageErrorTitle(t("Addons_Installed_Load_Error", "We couldn't load the installed add-ons.")), function () { loadPage(true); });
		}
		if (!A.pageData) {
			return loadingState(t("Addons_Checking_Installed", "Checking installed add-ons..."), 4);
		}
		if (route.view === "detail") {
			return viewInstalledDetail(route.params.id);
		}
		if (route.view === "remove") {
			return viewRemoveConsent(route.params.id);
		}
		if (!A.pageData.addons) {
			return loadingState(t("Addons_Checking_Installed", "Checking installed add-ons..."), 3);
		}
		if (route.view === "revocation") {
			return viewRevocation(route.params.id);
		}
		if (route.view === "review") {
			return viewNeedsReview();
		}
		return viewInstalledList();
	}

	function viewInstalledList() {
		var wrap = el("div", "addons-stack");
		var addons = installedAddons();
		var packages = installedPackages();
		var actions = [];
		if (A.state && A.state.updates.count) {
			actions.push(linkButton(A.state.updates.count + " " + t("Addons_Updates_Available", "updates available"), crossHref("updates", "default", {}), { className: "is-small" }));
		}
		if (A.state && A.state.entware.state === "not_set_up") {
			actions.push(linkButton(t("Addons_Set_Up_Entware", "Set up Entware"), crossHref("settings", "setup", {}), { className: "is-primary is-small" }));
		}
		append(wrap, pageHeader(t("Addons_Tab_Installed", "Installed"), t("Addons_Installed_Subtitle", "Managed dependencies are installed and removed with their add-on. External packages are visible but locked."), actions));
		var filterRow = el("div", "addons-btn-row");
		[["all", t("Addons_All", "All")], ["addons", t("Addons_Addons", "Add-ons")], ["dependencies", t("Addons_Dependencies", "Dependencies")], ["external", t("Addons_External", "External")]].forEach(function (item) {
			var active = A.installedFilter === item[0];
			append(filterRow, actionButton(item[1], {
				className: (active ? "is-primary " : "") + "is-small",
				onClick: function () {
					A.installedFilter = item[0];
					render(true);
				}
			}));
		});
		var search = document.createElement("input");
		search.type = "search";
		search.className = "addons-input";
		search.placeholder = t("Addons_Search_Installed", "Search installed add-ons...");
		search.value = A.installedQuery;
		search.style.maxWidth = "300px";
		search.setAttribute("aria-label", t("Addons_Search_Installed", "Search installed add-ons..."));
		search.addEventListener("input", function () {
			A.installedQuery = search.value;
			applyInstalledFilters();
		});
		append(filterRow, search);
		append(wrap, filterRow);

		var rows = [];
		addons.forEach(function (addon) {
			var group = addon.external ? "external" : (addon.managed === false ? "dependencies" : "addons");
			rows.push({
				group: group,
				search: (addon.name + " " + addon.id + " " + addon.version).toLowerCase(),
				node: installedRow(addon, false)
			});
		});
		packages.forEach(function (pkg) {
			var group = pkg.external ? "external" : "dependencies";
			rows.push({
				group: group,
				search: (pkg.name + " " + pkg.version).toLowerCase(),
				node: installedRow(pkg, true)
			});
		});
		if (!rows.length) {
			if (A.state && A.state.entware.state === "not_set_up") {
				append(wrap, emptyState(t("Addons_Not_Set_Up_Yet", "Add-ons isn't set up yet"), t("Addons_Not_Set_Up_Text", "Set up Entware on USB storage before installing add-ons."), [
					linkButton(t("Addons_Set_Up_Entware", "Set up Entware"), crossHref("settings", "setup", {}), { className: "is-primary" })
				]));
			} else {
				append(wrap, emptyState(t("Addons_Nothing_Installed", "Nothing installed yet"), t("Addons_Nothing_Installed_Text", "Browse the catalog to install an add-on."), [
					linkButton(t("Addons_Browse_Addons", "Browse add-ons"), crossHref("discover", "default", {}), { className: "is-primary" })
				]));
			}
			return wrap;
		}
		var curatedCount = addons.filter(function (addon) { return !addon.external; }).length;
		if (!curatedCount && rows.length) {
			append(wrap, el("div", "addons-msg is-info", t("Addons_Only_External", "No curated add-ons are installed. External packages are visible but locked.")));
		}
		var display = rows;
		var tableRows = display.map(function (row) {
			return [
				row.node.cells[0],
				row.node.cells[1],
				row.node.cells[2],
				row.node.cells[3],
				row.node.cells[4],
				row.node.cells[5]
			];
		});
		var tableNode = table(
			[t("Addons_Name", "Name"), t("Addons_Version", "Version"), t("Addons_Status", "Status"), t("Addons_Auto_Start", "Auto-start"), t("Addons_Size", "Size"), t("Addons_Actions", "Actions")],
			tableRows,
			t("Addons_Installed_Caption", "Installed add-ons and packages")
		);
		tableNode.id = "addons-installed-table";
		var bodyRows = tableNode.querySelectorAll("tbody tr");
		for (var rowIndex = 0; rowIndex < display.length && rowIndex < bodyRows.length; rowIndex++) {
			bodyRows[rowIndex].setAttribute("data-installed-row", "1");
			bodyRows[rowIndex].setAttribute("data-group", display[rowIndex].group);
			bodyRows[rowIndex].setAttribute("data-search", display[rowIndex].search);
		}
		append(wrap, tableNode);
		var none = emptyState(t("Addons_No_Results", "No add-ons match these filters."), "", []);
		none.id = "addons-installed-none";
		none.style.display = "none";
		append(wrap, none);
		setTimeout(applyInstalledFilters, 0);
		return wrap;
	}

	function installedRow(item, isPackage) {
		var tr = document.createElement("tr");
		var nameCell = document.createElement("td");
		if (isPackage) {
			var packageLink = el("a", "addons-inline-link", item.name);
			packageLink.href = crossHref("discover", "raw-detail", { package: item.name });
			append(nameCell, packageLink);
			append(nameCell, el("span", "addons-muted", " " + t("Addons_Package", "package")));
		} else {
			var link = el("a", "addons-inline-link", item.name);
			link.href = viewHref("detail", { id: item.id });
			append(nameCell, link);
		}
		var versionCell = el("td", "", item.version || "");
		var stateCell = el("td");
		append(stateCell, isPackage ? el("span", "addons-state addons-state-unknown", item.external ? t("Addons_External_Locked", "External - locked") : (item.state === "not_installed" ? t("Addons_Not_Installed", "Not installed") : (STATE_LABELS[item.state] || item.state))) : stateNode(item));
		var autoCell = el("td", "", isPackage ? "-" : (item.autostart ? t("Addons_Yes", "Yes") : t("Addons_No", "No")));
		var sizeCell = el("td", "", item.size ? formatBytes(item.size) : "");
		var actionCell = el("td", "addons-cell-actions");
		if (isPackage) {
			append(actionCell, linkButton(t("Addons_Details", "Details"), crossHref("discover", "raw-detail", { package: item.name }), { className: "is-quiet is-small" }));
			if (item.managed && !item.external) {
				append(actionCell, linkButton(t("Addons_Remove", "Remove"), crossHref("discover", "raw-detail", { package: item.name }), { className: "is-danger is-small" }));
			} else {
				append(actionCell, el("span", "addons-muted", t("Addons_External_Locked", "External - locked")));
			}
		} else if (item.external) {
			append(actionCell, linkButton(t("Addons_Details", "Details"), viewHref("detail", { id: item.id }), { className: "is-quiet is-small" }));
			if (A.state && A.state.settings.advanced) {
				append(actionCell, linkButton(t("Addons_Manage_External", "Manage external"), crossHref("discover", "raw-detail", { package: item.id }), { className: "is-small" }));
			}
		} else if (item.managed === false) {
			append(actionCell, linkButton(t("Addons_Details", "Details"), viewHref("detail", { id: item.id }), { className: "is-quiet is-small" }));
			append(actionCell, el("span", "addons-muted", t("Addons_Dependency", "Dependency")));
		} else {
			append(actionCell, linkButton(t("Addons_Details", "Details"), viewHref("detail", { id: item.id }), { className: "is-quiet is-small" }));
			if (item.state === "running") {
				append(actionCell, serviceButton(t("Addons_Stop", "Stop"), "stop", item.id));
				append(actionCell, serviceButton(t("Addons_Restart", "Restart"), "restart", item.id));
			} else if (item.state !== "needs_review" && item.state !== "revoked" && item.state !== "storage_offline") {
				append(actionCell, serviceButton(t("Addons_Start", "Start"), "start", item.id));
			}
			if (A.state && A.state.updates.count) {
				append(actionCell, linkButton(t("Addons_Updates", "Updates"), crossHref("updates", "default", {}), { className: "is-small" }));
			}
			append(actionCell, linkButton(t("Addons_Remove", "Remove"), viewHref("remove", { id: item.id }), { className: "is-danger is-small" }));
		}
		[tr].forEach(function (row) {
			append(row, nameCell);
			append(row, versionCell);
			append(row, stateCell);
			append(row, autoCell);
			append(row, sizeCell);
			append(row, actionCell);
		});
		return tr;
	}

	function applyInstalledFilters() {
		var rows = document.querySelectorAll("#addons-installed-table tbody tr");
		var query = (A.installedQuery || "").toLowerCase();
		var visible = 0;
		for (var i = 0; i < rows.length; i++) {
			var group = rows[i].getAttribute("data-group");
			var search = rows[i].getAttribute("data-search") || "";
			var show = (A.installedFilter === "all" || group === A.installedFilter) && (!query || search.indexOf(query) !== -1);
			rows[i].style.display = show ? "" : "none";
			if (show) {
				visible++;
			}
		}
		var none = byId("addons-installed-none");
		if (none) {
			none.style.display = visible ? "none" : "";
		}
	}

	function serviceButton(label, op, id) {
		var gate = canMutate();
		if (!gate.ok) {
			return actionButton(label, { className: "is-small", disabled: true, reason: gate.reason });
		}
		if (A.state.job && A.state.job.addon_id === id && jobIsActive(A.state.job)) {
			return actionButton(label, { className: "is-small", disabled: true, reason: t("Addons_Busy_Addon", "Another operation is running on this add-on.") });
		}
		return actionButton(label, {
			className: "is-small",
			onClick: function (event, button) {
				submitOperation(op, { id: id }, {
					button: button,
					onSuccess: function () { loadPage(true); }
				});
			}
		});
	}

	function viewInstalledDetail(id) {
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Installed", "Installed"), href: viewHref("default", {}) },
			{ label: t("Addons_Details", "Details") }
		]));
		if (!ID_RE.test(id)) {
			append(wrap, emptyState(t("Addons_Not_Found", "We couldn't find that item"), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
			return wrap;
		}
		var addon = detailAddon(id) || findById(installedAddons(), id);
		if (!addon) {
			append(wrap, emptyState(t("Addons_Not_Installed_Message", "This add-on isn't installed."), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
			return wrap;
		}
		updateDocumentTitle(addon.name);
		var head = el("div", "addons-card-head");
		append(head, addonIcon(addon));
		var title = el("div");
		var h1 = el("h1", "addons-page-title", addon.name);
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(title, h1);
		append(title, buttonRow([trustBadge(addon), stateNode(addon)]));
		append(head, title);
		append(wrap, head);
		append(wrap, paragraph(addon.summary, "addons-page-subtitle"));
		append(wrap, metaList([
			[t("Addons_Version", "Version"), addon.version],
			[t("Addons_Installed", "Installed"), addon.installed_at],
			[t("Addons_Auto_Start", "Auto-start"), addon.autostart ? t("Addons_Yes", "Yes") : t("Addons_No", "No")],
			[t("Addons_Size", "Size"), addon.size ? formatBytes(addon.size) : ""],
			[t("Addons_Trust", "Trust"), trustBadge(addon)]
		]));
		if (addon.state === "revoked" || addon.revoked || addon.revocation) {
			append(wrap, el("div", "addons-msg is-danger", (addon.revocation && addon.revocation.summary) || t("Addons_Revoked_Reason", "This version was revoked. Update or remove it.")));
		}
		if (addon.state === "needs_review") {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_Needs_Review_Reason", "This firmware changed the compatibility fingerprint. Review the add-on before starting it.")));
		}
		var tabList = el("div", "addons-tabs");
		tabList.setAttribute("role", "tablist");
		tabList.setAttribute("aria-label", t("Addons_Detail_Sections", "Add-on sections"));
		var sections = [
			["overview", t("Addons_Overview", "Overview")],
			["config", t("Addons_Configuration", "Configuration")],
			["logs", t("Addons_Logs", "Logs")]
		];
		var panel = el("div", "addons-panel");
		panel.id = "addons-detail-panel";
		panel.setAttribute("role", "tabpanel");
		panel.tabIndex = 0;
		sections.forEach(function (item) {
			var selected = A.localSection === item[0];
			var tab = actionButton(item[1], {
				className: "addons-tab",
				onClick: function () {
					A.localSection = item[0];
					try {
						var nextParams = copyParams(A.route.params, { section: item[0] });
						history.replaceState({ addons: true, page: A.page, view: A.route.view, params: nextParams }, "", pageUrl(A.page, A.route.view, nextParams));
					} catch (e) {
						/* ignore */
					}
					render(true);
					var next = document.querySelector(".addons-tab[aria-selected='true']");
					if (next) {
						next.focus();
					}
				}
			});
			tab.setAttribute("role", "tab");
			tab.setAttribute("aria-selected", selected ? "true" : "false");
			tab.setAttribute("aria-controls", "addons-detail-panel");
			tab.id = "addons-tab-" + item[0];
			tab.addEventListener("keydown", function (event) {
				handleTabKeys(event, sections, item[0]);
			});
			append(tabList, tab);
		});
		append(wrap, tabList);
		append(wrap, panel);
		if (A.localSection === "overview") {
			append(panel, installedOverview(addon));
		} else if (A.localSection === "config") {
			append(panel, installedConfig(addon));
		} else {
			append(panel, installedLogs(addon));
		}
		var actions = [linkButton(t("Addons_Back", "Back"), viewHref("default", {}), { className: "is-quiet" })];
		if (addon.external) {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_External_Read_Only", "This package was installed outside Add-ons. It is visible but locked. Enable advanced mode to manage it.")));
		} else if (addon.managed !== false) {
			actions.push(linkButton(t("Addons_Remove", "Remove"), viewHref("remove", { id: addon.id }), { className: "is-danger" }));
			if (addon.state === "running") {
				actions.unshift(serviceButton(t("Addons_Restart", "Restart"), "restart", addon.id));
			} else if (addon.state !== "needs_review" && addon.state !== "revoked" && addon.state !== "storage_offline") {
				actions.unshift(serviceButton(t("Addons_Start", "Start"), "start", addon.id));
			}
		} else {
			append(wrap, el("div", "addons-msg is-info", t("Addons_Dependency_Read_Only", "This is a managed dependency. It is installed and removed with its add-on.")));
		}
		append(wrap, buttonRow(actions, true));
		return wrap;
	}

	function handleTabKeys(event, sections, current) {
		var index = -1;
		for (var i = 0; i < sections.length; i++) {
			if (sections[i][0] === current) {
				index = i;
			}
		}
		if (event.key === "ArrowRight") {
			index = (index + 1) % sections.length;
		} else if (event.key === "ArrowLeft") {
			index = (index - 1 + sections.length) % sections.length;
		} else if (event.key === "Home") {
			index = 0;
		} else if (event.key === "End") {
			index = sections.length - 1;
		} else {
			return;
		}
		event.preventDefault();
		var next = byId("addons-tab-" + sections[index][0]);
		if (next) {
			next.click();
			next.focus();
		}
	}

	function installedOverview(addon) {
		var wrap = el("div", "addons-stack");
		append(wrap, paragraph(addon.description || addon.summary || t("Addons_No_Description", "The catalog didn't include a description.")));
		if (addon.revocation) {
			var revocationBox = el("div", "addons-msg is-danger");
			append(revocationBox, paragraph(addon.revocation.summary || t("Addons_Revoked_Reason", "This version was revoked. Update or remove it.")));
			append(revocationBox, detailsBox(t("Addons_Details", "Details"), paragraph((addon.revocation.severity || "") + " " + (addon.revocation.fixed_in ? t("Addons_Fixed_In", "Fixed in") + " " + addon.revocation.fixed_in : ""), "addons-prewrap")));
			append(wrap, revocationBox);
		}
		append(wrap, section(t("Addons_Permissions", "Permissions"), [permissionList(addon.permissions)]));
		if (addon.dependents && addon.dependents.length) {
			append(wrap, section(t("Addons_Dependents", "Dependents"), [
				list(addon.dependents.map(function (dep) {
					return typeof dep === "string" ? dep : String(dep.name || dep.id || "");
				}))
			]));
		}
		if (addon.data_path) {
			append(wrap, section(t("Addons_Data_Location", "Data location"), [paragraph(bdi(addon.data_path), "addons-prewrap")]));
		}
		var link = externalInterfaceLink(addon, t("Addons_Open_Interface", "Open interface"));
		if (link) {
			append(wrap, section(t("Addons_External_Interface", "External interface"), [link]));
		}
		return wrap;
	}

	function installedConfig(addon) {
		var wrap = el("div", "addons-stack");
		var schema = addon.config_schema || [];
		if (!schema.length) {
			append(wrap, paragraph(t("Addons_No_Config", "This add-on doesn't provide native settings."), "addons-muted"));
			return wrap;
		}
		append(wrap, el("div", "addons-msg is-info", t("Addons_Config_Read_Only", "Configuration is shown read-only in this build. Saving add-on settings isn't part of the v1 API contract.")));
		schema.forEach(function (field) {
			var key = String(field.key || "");
			var label = field.label ? String(field.label) : (t("Addons_Config_Field", "Setting") + " " + key);
			var value = addon.config && addon.config[key] !== undefined ? addon.config[key] : field.default;
			var input;
			if (field.type === "bool") {
				var boolField = checkbox(label, { checked: value === true });
				boolField.input.disabled = true;
				append(wrap, boolField.wrap);
				return;
			}
			input = document.createElement("input");
			input.type = field.type === "secret" ? "password" : (field.type === "int" || field.type === "port" ? "number" : "text");
			input.className = "addons-input";
			input.disabled = true;
			if (field.type === "secret") {
				input.value = field.configured ? "********" : "";
			} else if (value !== undefined && value !== null) {
				input.value = String(value);
			}
			if (field.min !== undefined) {
				input.min = String(field.min);
			}
			if (field.max !== undefined) {
				input.max = String(field.max);
			}
			append(wrap, inputField(label, input, field.help || ""));
		});
		return wrap;
	}

	function installedLogs(addon) {
		var wrap = el("div", "addons-stack");
		if (!addon.logs) {
			append(wrap, emptyState(t("Addons_No_Logs", "No log entries yet."), t("Addons_No_Addon_Log_Hook", "This build's API contract doesn't define an add-on log download endpoint."), []));
			return wrap;
		}
		var logText = Array.isArray(addon.logs) ? addon.logs.join("\n") : String(addon.logs);
		var pre = el("pre", "addons-log");
		setText(pre, logText);
		append(wrap, pre);
		append(wrap, buttonRow([
			actionButton(t("Addons_Copy_Log", "Copy log"), { className: "is-small", onClick: function () { copyText(logText, t("Addons_Copied", "Copied.")); } })
		]));
		return wrap;
	}

	function viewRemoveConsent(id) {
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Installed", "Installed"), href: viewHref("default", {}) },
			{ label: t("Addons_Remove", "Remove") }
		]));
		if (!ID_RE.test(id)) {
			append(wrap, emptyState(t("Addons_Not_Found", "We couldn't find that item"), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
			return wrap;
		}
		var addon = detailAddon(id) || findById(installedAddons(), id);
		if (!addon) {
			append(wrap, emptyState(t("Addons_Not_Installed_Message", "This add-on isn't installed."), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
			return wrap;
		}
		var h1 = el("h1", "addons-page-title", t("Addons_Remove_Title", "Remove") + " " + addon.name);
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Remove_About", "Removing an add-on stops its service and removes its program files. Your data is kept by default."), "addons-page-subtitle"));
		var dependents = addon.dependents || [];
		if (dependents.length) {
			append(wrap, el("div", "addons-msg is-danger", t("Addons_Reverse_Dependents", "Other packages depend on this. Remove them first.")));
			append(wrap, section(t("Addons_Dependents", "Dependents"), [list(dependents)]));
		}
		append(wrap, section(t("Addons_Will_Remove", "What will be removed"), [
			list([
				t("Addons_Remove_Service", "The managed service and autostart entry."),
				t("Addons_Remove_Files", "Release files owned by Add-ons."),
				t("Addons_Remove_Rules", "Manager-owned firewall and DNS rules.")
			])
		]));
		append(wrap, section(t("Addons_Will_Keep", "What will be kept"), [
			list([
				t("Addons_Keep_Data", "Your data in the Add-ons data directory."),
				t("Addons_Keep_Backups", "Backups and the audit record.")
			]),
			addon.data_path ? paragraph(bdi(addon.data_path), "addons-prewrap addons-muted") : null
		]));
		append(wrap, section(t("Addons_Retention", "Data retention"), [
			paragraph(t("Addons_Remove_Keep_Default", "Data and backups are kept by default. The primary action removes the add-on and keeps your data."))
		]));
		var purgeBox = el("div", "addons-consent-box is-danger");
		append(purgeBox, el("h2", "", t("Addons_Delete_Data", "Remove and delete data")));
		append(purgeBox, paragraph(t("Addons_Delete_Data_Warning", "This deletes the add-on's data and backups. It can't be undone. Type DELETE to confirm.")));
		var purgeTyped = document.createElement("input");
		purgeTyped.type = "text";
		purgeTyped.className = "addons-input";
		purgeTyped.autocomplete = "off";
		append(purgeBox, inputField(t("Addons_Type_Delete", "Type DELETE to confirm"), purgeTyped, ""));
		var purgePassword = document.createElement("input");
		purgePassword.type = "password";
		purgePassword.className = "addons-input";
		purgePassword.autocomplete = "off";
		append(purgeBox, inputField(t("Addons_Password_Reauth", "Router password (re-authentication required)"), purgePassword, ""));
		var purgeGate = canMutate();
		var purgeButton = actionButton(t("Addons_Remove_Delete", "Remove and delete data"), {
			className: "is-danger-solid",
			disabled: !purgeGate.ok || dependents.length > 0,
			reason: !purgeGate.ok ? purgeGate.reason : (dependents.length ? t("Addons_Reverse_Dependents", "Other packages depend on this. Remove them first.") : ""),
			onClick: function () {
				if (dependents.length) {
					announce(t("Addons_Reverse_Dependents", "Other packages depend on this. Remove them first."));
					return;
				}
				if (purgeTyped.value.trim().toUpperCase() !== "DELETE") {
					purgeTyped.value = "";
					announce(t("Addons_Typed_Mismatch", "The confirmation phrase didn't match."));
					return;
				}
				doReauth(purgePassword.value, function (token) {
					purgePassword.value = "";
					submitOperation("remove", {
						id: addon.id,
						version: addon.version,
						idempotency_key: newIdempotencyKey(),
						purge: true,
						reauth_token: token,
						consent: { permissions_hash: addon.permissions_hash || "", manifest_hash: addon.manifest_hash || "", typed: "DELETE", accepted: true }
					}, { onSuccess: function () { navigate("installed", "default", {}, true); } });
				}, function (error) {
					purgePassword.value = "";
					if (error && error.message) {
						announce(error.message);
					}
				});
			}
		});
		append(purgeBox, buttonRow([purgeButton], true));
		append(wrap, detailsBox(t("Addons_Advanced_Remove", "Advanced removal"), purgeBox));

		var keepGate = canMutate();
		var dependentsBlocked = dependents.length > 0;
		var removeButton = actionButton(t("Addons_Remove_Keep", "Remove and keep data"), {
			className: "is-primary",
			disabled: !keepGate.ok || dependentsBlocked,
			reason: !keepGate.ok ? keepGate.reason : (dependentsBlocked ? t("Addons_Reverse_Dependents", "Other packages depend on this. Remove them first.") : ""),
			onClick: function (event, button) {
				submitOperation("remove", {
					id: addon.id,
					version: addon.version,
					idempotency_key: newIdempotencyKey(),
					purge: false,
					consent: { permissions_hash: addon.permissions_hash || "", manifest_hash: addon.manifest_hash || "", typed: "", accepted: true }
				}, {
					button: button,
					onSuccess: function () { navigate("installed", "default", {}, true); }
				});
			}
		});
		append(wrap, buttonRow([
			linkButton(t("Addons_Cancel", "Cancel"), viewHref("detail", { id: addon.id }), { className: "is-quiet" }),
			removeButton
		], true));
		return wrap;
	}

	function viewRevocation(id) {
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Installed", "Installed"), href: viewHref("default", {}) },
			{ label: t("Addons_Revocation", "Security notice") }
		]));
		var revoked = installedAddons().filter(function (addon) { return addon.revoked || addon.state === "revoked"; });
		var addon = id ? findById(revoked, id) : revoked[0];
		var count = A.state ? A.state.addons.revoked : revoked.length;
		if (!count && !revoked.length) {
			append(wrap, emptyState(t("Addons_Revocation_Inactive", "This notice is no longer active."), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
			return wrap;
		}
		var h1 = el("h1", "addons-page-title", t("Addons_Revocation_Title", "Security notice"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		if (!addon) {
			append(wrap, paragraph(t("Addons_Revocation_Count", "One or more installed add-ons were revoked. Review the installed list and update or remove them."), "addons-page-subtitle"));
		} else {
			var notice = addon.revocation || {};
			append(wrap, paragraph(t("Addons_Revocation_About", "Merlin revoked this version. Your data wasn't deleted."), "addons-page-subtitle"));
			append(wrap, metaList([
				[t("Addons_Name", "Name"), addon.name],
				[t("Addons_Version", "Version"), notice.version || addon.version],
				[t("Addons_Severity", "Severity"), notice.severity || "high"],
				[t("Addons_Reason", "Reason"), notice.reason || ""],
				[t("Addons_Fixed_In", "Fixed in"), notice.fixed_in || ""],
				[t("Addons_CVE", "CVE"), notice.cve || ""]
			]));
			if (notice.summary) {
				append(wrap, el("div", "addons-msg is-danger", String(notice.summary)));
			}
			if (notice.severity === "critical") {
				append(wrap, el("div", "addons-msg is-danger", A.state && A.state.manager.state !== "unavailable"
					? t("Addons_Revocation_Stopped", "The service was stopped. Starting it is disabled until you update or remove the add-on.")
					: t("Addons_Revocation_Manager_Down", "The manager is unavailable, so it cannot stop the service. Use the command line to stop it.")));
			} else {
				append(wrap, el("div", "addons-msg is-warning", t("Addons_Revocation_Warning", "Existing use is allowed with this warning. The affected version is blocked for new installs.")));
			}
			if (notice.url && safeHttpUrl(notice.url) && /^https:/i.test(notice.url)) {
				var advisory = el("a", "addons-inline-link", notice.url);
				advisory.href = notice.url;
				advisory.target = "_blank";
				advisory.rel = "noopener noreferrer";
				append(wrap, paragraph(advisory));
			}
			var actions = [linkButton(t("Addons_Back", "Back"), viewHref("default", {}), { className: "is-quiet" })];
			var update = findUpdate(addon.id);
			if (notice.fixed_in && (update || (A.state && A.state.updates.count))) {
				actions.push(linkButton(t("Addons_Review_Updates", "Review updates"), crossHref("updates", "default", {}), { className: "is-primary" }));
			} else {
				actions.push(linkButton(t("Addons_Remove", "Remove"), viewHref("remove", { id: addon.id }), { className: "is-danger" }));
			}
			if (notice.severity !== "critical") {
				actions.push(actionButton(t("Addons_Keep_With_Warning", "Keep with warning"), {
					onClick: function () {
						addBanner("revocation-ack", "warning", t("Addons_Revocation_Acknowledged", "The warning was acknowledged for this session."), { dismissible: true });
						renderBanners();
					}
				}));
			}
			append(wrap, buttonRow(actions, true));
		}
		return wrap;
	}

	function viewNeedsReview() {
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Installed", "Installed"), href: viewHref("default", {}) },
			{ label: t("Addons_Needs_Review", "Needs review") }
		]));
		var items = installedAddons().filter(function (addon) {
			return addon.state === "needs_review" || addon.needs_review === true;
		});
		var count = A.state ? A.state.addons.needs_review : items.length;
		if (!items.length && !count) {
			append(wrap, emptyState(t("Addons_No_Review", "No add-ons need review."), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
			return wrap;
		}
		var h1 = el("h1", "addons-page-title", t("Addons_Needs_Review", "Needs review"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Review_About", "This firmware changed the add-on compatibility fingerprint. Add-ons are stopped and won't auto-start until you review them. Your data and settings are unchanged."), "addons-page-subtitle"));
		if (!items.length) {
			append(wrap, paragraph(t("Addons_Review_Count", "One or more installed add-ons need review. Open the installed list to review them."), "addons-muted"));
			append(wrap, linkButton(t("Addons_View_Installed", "View Installed"), viewHref("default", {})));
			return wrap;
		}
		var bulk = actionButton(t("Addons_Review_All", "Review all compatible"), {
			className: "is-primary",
			disabled: !canMutate().ok,
			reason: canMutate().reason,
			onClick: function () {
				var compatible = items.filter(function (item) { return item.compatible !== false && !item.revoked; });
				reviewSequential(compatible, 0);
			}
		});
		append(wrap, buttonRow([bulk]));
		items.forEach(function (addon) {
			var card = section(addon.name + (addon.version ? " " + addon.version : ""), [
				paragraph(t("Addons_Needs_Review_Reason", "This firmware changed the compatibility fingerprint. Review the add-on before starting it.")),
				addon.review ? detailsBox(t("Addons_Review_Details", "Compatibility details"), paragraph(JSON.stringify(addon.review), "addons-prewrap")) : null,
				buttonRow([
					actionButton(t("Addons_Review_Enable", "Review and enable"), {
						className: "is-primary is-small",
						disabled: addon.compatible === false || addon.revoked || !canMutate().ok,
						reason: addon.compatible === false ? t("Addons_Incompatible_Reason", "Not compatible with this router's firmware or architecture.") : (!canMutate().ok ? canMutate().reason : ""),
						onClick: function (event, button) {
							submitOperation("start", { id: addon.id }, {
								button: button,
								onSuccess: function () { loadPage(true); }
							});
						}
					}),
					actionButton(t("Addons_Keep_Disabled", "Keep disabled"), {
						className: "is-small",
						onClick: function (event, button) {
							submitOperation("stop", { id: addon.id }, { button: button, onSuccess: function () { loadPage(true); } });
						}
					}),
					actionButton(t("Addons_Roll_Back", "Roll back"), {
						className: "is-small",
						disabled: !canMutate().ok,
						reason: canMutate().reason,
						onClick: function (event, button) {
							submitOperation("rollback", { id: addon.id }, { button: button, onSuccess: function () { loadPage(true); } });
						}
					}),
					linkButton(t("Addons_Remove", "Remove"), viewHref("remove", { id: addon.id }), { className: "is-danger is-small" })
				])
			]);
			append(wrap, card);
		});
		return wrap;
	}

	function reviewSequential(items, index) {
		if (index >= items.length) {
			announce(t("Addons_Review_All_Queued", "Review requests queued."));
			loadPage(true);
			return;
		}
		submitOperation("start", { id: items[index].id }, {
			onSuccess: function () {
				reviewSequential(items, index + 1);
			},
			onError: function () {
				announce(t("Addons_Review_All_Stopped", "Some add-ons couldn't be reviewed. Review them individually."));
			}
		});
	}

	/* --------------------------------------------------------------------- */
	/* Updates                                                               */
	/* --------------------------------------------------------------------- */

	function renderUpdates() {
		var route = A.route;
		updateDocumentTitle(route.view === "update" && route.params.id ? route.params.id : "");
		if (!A.pageData && A.pageError) {
			return errorState(pageErrorTitle(t("Addons_Updates_Load_Error", "We couldn't check for updates.")), function () { loadPage(true); });
		}
		if (!A.pageData) {
			return loadingState(t("Addons_Checking_Updates", "Checking for updates..."), 4);
		}
		if (route.view === "update") {
			return viewUpdateConsent(route.params.id, route.params.version);
		}
		return viewUpdatesList();
	}

	function viewUpdatesList() {
		var wrap = el("div", "addons-stack");
		var s = A.state || normalizeState({});
		var checked = A.pageData.checked || s.catalog.last_checked || "";
		var gate = canMutate();
		append(wrap, pageHeader(t("Addons_Tab_Updates", "Updates"), t("Addons_Updates_Subtitle", "Security updates are listed first. Update all doesn't include raw Entware packages, major-version changes, or add-ons marked manual update only."), [
			actionButton(t("Addons_Check_Again", "Check again"), {
				className: "is-small",
				disabled: !gate.ok,
				reason: gate.ok ? "" : gate.reason,
				onClick: function (event, button) {
					submitOperation("catalog.refresh", {}, {
						button: button,
						onSuccess: function () { loadPage(true); loadState(false); }
					});
				}
			})
		]));
		append(wrap, metaList([
			[t("Addons_Last_Checked", "Last checked"), checked ? formatDateTime(checked) : ""],
			[t("Addons_Auto_Update", "Auto-update"), s.settings.auto_update === "off" ? t("Addons_Auto_Off", "Off") : s.settings.auto_update === "all" ? t("Addons_Auto_All", "All curated") : t("Addons_Auto_Security", "Security only")]
		]));
		var updates = updateItems();
		if (!updates.length) {
			append(wrap, emptyState(t("Addons_All_Up_To_Date", "Everything is up to date."), checked ? t("Addons_Last_Checked", "Last checked") + ": " + formatDateTime(checked) : "", [
				actionButton(t("Addons_Check_Again", "Check again"), { onClick: function () { loadPage(true); } })
			]));
			return wrap;
		}
		var security = updates.filter(function (item) { return item.security; });
		var addonUpdates = updates.filter(function (item) { return !item.security && !item.manual && !item.breaking && !item.permissions_changed; });
		var manual = updates.filter(function (item) { return !item.security && (item.manual || item.breaking || item.permissions_changed); });
		if (security.length) {
			append(wrap, updateSection(t("Addons_Security_Updates", "Security updates"), security));
		}
		if (addonUpdates.length) {
			append(wrap, updateSection(t("Addons_Addon_Updates", "Add-on updates"), addonUpdates));
		}
		if (manual.length) {
			append(wrap, updateSection(t("Addons_Manual_Review", "Manual review"), manual));
		}
		var eligible = updates.filter(function (item) { return !item.breaking && !item.manual && !item.permissions_changed; });
		var actions = [];
		if (eligible.length) {
			actions.push(actionButton(t("Addons_Update_All", "Update all eligible") + " (" + eligible.length + ")", {
				className: "is-primary",
				disabled: !gate.ok,
				reason: gate.ok ? "" : gate.reason,
				onClick: function () { confirmUpdateAll(eligible); }
			}));
		}
		append(wrap, buttonRow(actions, true));
		append(wrap, paragraph(t("Addons_Not_Included", "External packages and raw Entware packages are never updated here."), "addons-muted"));
		return wrap;
	}

	function versionTransition(current, available) {
		var span = el("span");
		append(span, bdi(current || ""));
		append(span, el("span", "", " \u2192 "));
		append(span, bdi(available || ""));
		return span;
	}

	function updateSection(title, items) {
		var rows = items.map(function (item) {
			var name = el("a", "addons-inline-link", item.name);
			name.href = crossHref("discover", "detail", { id: item.id });
			var badges = el("span");
			if (item.security) {
				append(badges, el("span", "addons-badge addons-badge-review", t("Addons_Security", "Security")));
			}
			if (item.permissions_changed) {
				append(badges, el("span", "addons-badge addons-badge-review", t("Addons_Permissions_Changed", "Permissions changed")));
			}
			if (item.manual || item.breaking) {
				append(badges, el("span", "addons-badge addons-badge-external", t("Addons_Manual_Only", "Manual only")));
			}
			if (item.restart_required) {
				append(badges, el("span", "addons-badge addons-badge-review", t("Addons_Restart_Required", "Restart required")));
			}
			var sizeText = item.size ? formatBytes(item.size) : "";
			if (item.disk_delta) {
				sizeText += " (" + (item.disk_delta > 0 ? "+" : "-") + formatBytes(Math.abs(item.disk_delta)) + ")";
			}
			var actions = el("span");
			append(actions, linkButton(t("Addons_Changelog", "Changelog"), crossHref("discover", "detail", { id: item.id }), { className: "is-quiet is-small" }));
			append(actions, linkButton(t("Addons_Update", "Update"), crossHref("updates", "update", { id: item.id, version: item.available }), { className: "is-primary is-small" }));
			return [
				name,
				versionTransition(item.current, item.available),
				sizeText,
				badges,
				actions
			];
		});
		return section(title, [
			table([t("Addons_Name", "Name"), t("Addons_Version", "Version"), t("Addons_Size", "Size"), t("Addons_Status", "Status"), t("Addons_Actions", "Actions")], rows, title)
		]);
	}

	function confirmUpdateAll(eligible) {
		var body = el("div");
		append(body, paragraph(t("Addons_Update_All_Confirm", "Queue updates for the eligible add-ons? Add-ons that add permissions or change major versions are excluded.")));
		append(body, list(eligible.map(function (item) { return item.name + " " + item.current + " \u2192 " + item.available; })));
		showModal(t("Addons_Update_All", "Update all eligible"), body, [
			actionButton(t("Addons_Cancel", "Cancel"), { className: "is-quiet", onClick: closeModal }),
			actionButton(t("Addons_Update", "Update"), {
				className: "is-primary",
				onClick: function () {
					closeModal();
					updateSequential(eligible, 0, 0);
				}
			})
		]);
	}

	function updateSequential(items, index, queued) {
		if (index >= items.length) {
			announce(queued + " " + t("Addons_Updates_Queued", "updates queued."));
			loadPage(true);
			return;
		}
		var item = items[index];
		submitOperation("update", {
			id: item.id,
			version: item.available,
			idempotency_key: newIdempotencyKey(),
			consent: { permissions_hash: item.permissions_hash || "", manifest_hash: item.manifest_hash || "", typed: "", accepted: true }
		}, {
			onSuccess: function () {
				updateSequential(items, index + 1, queued + 1);
			},
			onError: function () {
				announce(t("Addons_Update_All_Stopped", "Some updates couldn't be queued. Review them individually."));
				loadPage(true);
			}
		});
	}

	function viewUpdateConsent(id, version) {
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Updates", "Updates"), href: viewHref("default", {}) },
			{ label: t("Addons_Update", "Update") }
		]));
		if (!ID_RE.test(id)) {
			append(wrap, emptyState(t("Addons_Not_Found", "We couldn't find that item"), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
			return wrap;
		}
		var update = findUpdate(id);
		if (!update) {
			append(wrap, emptyState(t("Addons_Already_Up_To_Date", "This add-on is already up to date."), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
			return wrap;
		}
		var chosen = VERSION_RE.test(version || "") ? version : update.available;
		if (chosen !== update.available) {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_Update_Version_Changed", "This update changed while the page was open. Review the new version.")));
			chosen = update.available;
		}
		var h1 = el("h1", "addons-page-title", t("Addons_Update_Title", "Update") + " " + update.name);
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Update_About", "Review the version change, permissions, and restart impact before continuing."), "addons-page-subtitle"));
		var size = update.download_size || update.size;
		var diskDeltaText = "";
		if (update.disk_delta) {
			diskDeltaText = (update.disk_delta > 0 ? "+" : "-") + formatBytes(Math.abs(update.disk_delta));
		}
		append(wrap, metaList([
			[t("Addons_Current", "Current"), update.current],
			[t("Addons_Available", "Available"), update.available],
			[t("Addons_Size", "Size"), size ? formatBytes(size) : ""],
			[t("Addons_Disk_Delta", "Disk impact"), diskDeltaText],
			[t("Addons_Restart_Impact", "Restart impact"), update.restart_required ? t("Addons_Restart_Required", "Restart required") : t("Addons_No_Restart", "No restart expected")],
			[t("Addons_Security", "Security"), update.security ? t("Addons_Yes", "Yes") : t("Addons_No", "No")]
		]));
		if (update.security) {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_Security_Update", "This is a security update. It is listed first and still requires your consent.")));
		}
		if (update.permissions_changed) {
			append(wrap, el("div", "addons-msg is-danger", t("Addons_Permissions_Changed_Warning", "This update adds or changes permissions. Review the new permission set before continuing.")));
		}
		append(wrap, section(t("Addons_What_Will_Happen", "What will happen"), [
			list([
				t("Addons_Update_Step_1", "Download and verify the new signed version."),
				t("Addons_Update_Step_2", "Keep the previous release for rollback when the manifest allows it."),
				t("Addons_Update_Step_3", "Restart the service and check its health."),
				t("Addons_Update_Step_4", "Shared dependency changes are not rolled back.")
			], true)
		]));
		var addedPermissions = (update.permissions_added || []).map(function (perm) { return typeof perm === "string" ? { id: perm } : perm; });
		var removedPermissions = (update.permissions_removed || []).map(function (perm) { return typeof perm === "string" ? { id: perm } : perm; });
		var unchangedPermissions = update.permissions_unchanged || [];
		var permissionDeltaNodes = [];
		if (addedPermissions.length) {
			permissionDeltaNodes.push(el("h3", "", t("Addons_Permissions_Added", "Added")));
			permissionDeltaNodes.push(list(addedPermissions.map(function (perm) { return permissionLabel(perm).label + (permissionScope(perm) ? " (" + permissionScope(perm) + ")" : ""); })));
		}
		if (removedPermissions.length) {
			permissionDeltaNodes.push(el("h3", "", t("Addons_Permissions_Removed", "Removed")));
			permissionDeltaNodes.push(list(removedPermissions.map(function (perm) { return permissionLabel(perm).label; })));
		}
		if (unchangedPermissions.length) {
			permissionDeltaNodes.push(detailsBox(t("Addons_Permissions_Unchanged", "Unchanged") + " (" + unchangedPermissions.length + ")", list(unchangedPermissions.map(function (perm) { return permissionLabel(typeof perm === "string" ? { id: perm } : perm).label; }))));
		}
		if (!permissionDeltaNodes.length) {
			permissionDeltaNodes.push(paragraph(update.permissions_changed
				? t("Addons_Permission_Delta_Changed", "Permissions changed. Confirm the update to continue.")
				: t("Addons_Permission_Delta_None", "This update doesn't add or remove permissions."), update.permissions_changed ? "" : "addons-muted"));
		}
		append(wrap, section(t("Addons_Permission_Delta", "Permission changes"), permissionDeltaNodes));
		var dependencyNodes = [];
		if (update.dependencies_added.length) {
			dependencyNodes.push(el("h3", "", t("Addons_Dependencies_Added", "Added dependencies")));
			dependencyNodes.push(list(update.dependencies_added.map(function (dep) { return typeof dep === "string" ? dep : String(dep.name || dep.id || "") + (dep.version ? " " + dep.version : ""); })));
		}
		if (update.dependencies_removed.length) {
			dependencyNodes.push(el("h3", "", t("Addons_Dependencies_Removed", "Removed dependencies")));
			dependencyNodes.push(list(update.dependencies_removed.map(function (dep) { return typeof dep === "string" ? dep : String(dep.name || dep.id || ""); })));
		}
		if (update.dependencies_upgraded.length) {
			dependencyNodes.push(el("h3", "", t("Addons_Dependencies_Upgraded", "Upgraded dependencies")));
			dependencyNodes.push(list(update.dependencies_upgraded.map(function (dep) { return typeof dep === "string" ? dep : String(dep.name || dep.id || "") + (dep.from ? " " + dep.from : "") + (dep.to ? " to " + dep.to : dep.version ? " " + dep.version : ""); })));
		}
		if (!dependencyNodes.length) {
			dependencyNodes.push(paragraph(t("Addons_No_Dependency_Changes", "No dependency changes were provided. Shared dependency changes are not rolled back."), "addons-muted"));
		}
		append(wrap, section(t("Addons_Dependency_Delta", "Dependency changes"), dependencyNodes));
		var unknownAdded = addedPermissions.some(function (perm) { return !PERMISSION_LABELS[perm.id]; });
		if (unknownAdded) {
			append(wrap, el("div", "addons-msg is-danger", t("Addons_Unknown_Permission_Block", "This add-on declares a permission this firmware doesn't know. The install is blocked.")));
		}
		var needsStepUp = update.requires_step_up === true || update.high_risk === true || consentNeedsStepUp(addedPermissions);
		var consent = consentGate({
			ackLabel: t("Addons_Update_Ack", "I understand this update runs third-party code with these permissions."),
			typed: needsStepUp ? "ALLOW" : "",
			reauth: needsStepUp,
			permissionsHash: update.permissions_hash || "",
			manifestHash: update.manifest_hash || "",
			submitLabel: t("Addons_Update", "Update"),
			onSubmit: function (consentValue, token) {
				if (unknownAdded) {
					announce(t("Addons_Unknown_Permission_Block", "This add-on declares a permission this firmware doesn't know. The install is blocked."));
					return;
				}
				submitOperation("update", {
					id: update.id,
					version: chosen,
					idempotency_key: newIdempotencyKey(),
					reauth_token: token,
					consent: consentValue
				}, {
					onSuccess: function () { announce(t("Addons_Update_Queued", "Update queued.")); }
				});
			}
		});
		append(wrap, consent.node);
		append(wrap, buttonRow([linkButton(t("Addons_Cancel", "Cancel"), viewHref("default", {}), { className: "is-quiet" })], true));
		return wrap;
	}

	/* --------------------------------------------------------------------- */
	/* Activity                                                              */
	/* --------------------------------------------------------------------- */

	function renderActivity() {
		var route = A.route;
		updateDocumentTitle(route.view === "job" ? t("Addons_Job", "Job") : "");
		if (!A.pageData && A.pageError) {
			return errorState(pageErrorTitle(t("Addons_Activity_Load_Error", "Activity is unavailable while the manager is down.")), function () { loadPage(true); });
		}
		if (!A.pageData) {
			return loadingState(t("Addons_Loading_Activity", "Loading activity..."), 4);
		}
		if (route.view === "job") {
			return viewJobDetail(route.params.job);
		}
		return viewActivityList();
	}

	function viewActivityList() {
		var wrap = el("div", "addons-stack");
		append(wrap, pageHeader(t("Addons_Tab_Activity", "Activity"), t("Addons_Activity_Subtitle", "Jobs continue if you close this page. Cancellation is available only at safe points."), [
			linkButton(t("Addons_Browse_Addons", "Browse add-ons"), crossHref("discover", "default", {}), { className: "is-small" })
		]));
		var job = A.pageData.job || (A.state ? A.state.job : null);
		if (job) {
			append(wrap, jobCard(job, jobIsActive(job) ? t("Addons_Active_Job", "Active job") : t("Addons_Last_Job", "Last job")));
		}
		if (A.pageData.queue && A.pageData.queue.length) {
			append(wrap, section(t("Addons_Queue", "Queue"), [
				table([t("Addons_Position", "Position"), t("Addons_Operation", "Operation"), t("Addons_Name", "Name"), t("Addons_Actions", "Actions")], A.pageData.queue.map(function (item, index) {
					var name = item.addon_name || item.addon_id || "";
					return [String(index + 1), String(item.operation || ""), name, actionButton(t("Addons_Cancel", "Cancel"), { className: "is-small", onClick: function () { cancelJob(item.id); } })];
				}), t("Addons_Queue", "Queue"))
			]));
		}
		if (A.pageData.history && A.pageData.history.length) {
			append(wrap, historySection(A.pageData.history));
		} else if (!job) {
			append(wrap, emptyState(t("Addons_No_Activity", "No activity yet."), t("Addons_No_Activity_Text", "Installs, updates, and removals appear here."), [
				linkButton(t("Addons_Browse_Addons", "Browse add-ons"), crossHref("discover", "default", {}), { className: "is-primary" })
			]));
		} else {
			append(wrap, paragraph(t("Addons_No_History_Hook", "This build's API contract doesn't provide activity history."), "addons-muted"));
		}
		return wrap;
	}

	function jobCard(job, title) {
		var box = section(title || t("Addons_Active_Job", "Active job"), [
			paragraph((job.operation || t("Addons_Job", "Job")) + (job.addon_name || job.addon_id ? ": " + (job.addon_name || job.addon_id) : "") + (job.version ? " " + job.version : "")),
			metaList([
				[t("Addons_State", "State"), stateLabelForJob(job.state)],
				[t("Addons_Step", "Step"), job.step],
				[t("Addons_Elapsed", "Elapsed"), formatDuration(job.started, job.updated)],
				[t("Addons_Progress", "Progress"), formatPercent(job.progress)]
			])
		]);
		if (job.progress !== null && job.progress !== undefined) {
			var progress = el("div", "addons-progress");
			progress.setAttribute("role", "progressbar");
			progress.setAttribute("aria-valuemin", "0");
			progress.setAttribute("aria-valuemax", "100");
			progress.setAttribute("aria-valuenow", String(Math.round(number(job.progress) <= 1 ? number(job.progress) * 100 : number(job.progress))));
			var bar = el("span");
			bar.style.width = formatPercent(job.progress) || "0%";
			append(progress, bar);
			append(box, progress);
		}
		var actions = [linkButton(t("Addons_View_Job", "View job"), viewHref("job", { job: job.id }), { className: "is-primary is-small" })];
		if (jobIsActive(job) && job.cancel_safe === true) {
			actions.push(actionButton(t("Addons_Cancel", "Cancel"), { className: "is-danger is-small", onClick: function () { cancelJob(job.id); } }));
		} else if (jobIsActive(job)) {
			actions.push(el("span", "addons-muted", t("Addons_Cancel_Unavailable", "Cancel unavailable after changes start.")));
		}
		append(box, buttonRow(actions));
		return box;
	}

	function historySection(history) {
		var rows = history.map(function (item) {
			var name = item.addon_name || item.addon_id || "";
			return [
				formatDateTime(item.time || item.started),
				String(item.operation || ""),
				name,
				stateLabelForJob(item.state || item.result),
				item.duration || (item.started ? formatDuration(item.started, item.updated) : ""),
				String(item.requester || item.user || "")
			];
		});
		return section(t("Addons_History", "History"), [
			table([t("Addons_Time", "Time"), t("Addons_Operation", "Operation"), t("Addons_Name", "Name"), t("Addons_Result", "Result"), t("Addons_Duration", "Duration"), t("Addons_User", "User")], rows, t("Addons_History", "History"))
		]);
	}

	function viewJobDetail(jobId) {
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Activity", "Activity"), href: viewHref("default", {}) },
			{ label: t("Addons_Job", "Job") }
		]));
		var job = A.pageData.job || (A.state ? A.state.job : null);
		if (!JOB_RE.test(jobId || "") || !job || job.id !== jobId) {
			append(wrap, emptyState(t("Addons_Job_Not_Available", "This job isn't available. It may have expired."), "", [linkButton(t("Addons_Back_To_Activity", "Back to Activity"), viewHref("default", {}))]));
			return wrap;
		}
		updateDocumentTitle(job.addon_name || job.addon_id || job.id);
		var h1 = el("h1", "addons-page-title", (job.operation || t("Addons_Job", "Job")) + (job.addon_name || job.addon_id ? ": " + (job.addon_name || job.addon_id) : ""));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, metaList([
			[t("Addons_Version", "Version"), job.version],
			[t("Addons_State", "State"), stateLabelForJob(job.state)],
			[t("Addons_Requester", "Requester"), job.requester],
			[t("Addons_Started", "Started"), formatDateTime(job.started)],
			[t("Addons_Updated", "Updated"), formatDateTime(job.updated)],
			[t("Addons_Elapsed", "Elapsed"), formatDuration(job.started, job.updated)]
		]));
		if (A.managerDown || (A.state && (A.state.manager.state === "unavailable" || A.state.manager.state === "restarting"))) {
			append(wrap, el("div", "addons-msg is-danger", t("Addons_Job_Unknown_Manager", "Job status unknown - manager unavailable")));
		}
		if (job.state === "failed" || job.state === "rollback_failed" || job.state === "interrupted") {
			append(wrap, el("div", "addons-msg is-danger", job.state === "rollback_failed"
				? t("Addons_Rollback_Failed_Impact", "Automatic recovery didn't finish. Don't retry. Export diagnostics and follow the recovery steps.")
				: job.state === "interrupted"
					? t("Addons_Job_Interrupted_Impact", "The router restarted before the job finished. Review the add-on before trying again.")
					: t("Addons_Job_Failed", "The job didn't finish. Review the log before trying again.")));
		}
		if (job.error) {
			var errorText = typeof job.error === "string" ? job.error : JSON.stringify(job.error);
			append(wrap, detailsBox(t("Addons_Details", "Details"), paragraph(errorText, "addons-prewrap")));
		}
		var steps = jobCard(job, jobIsActive(job) ? t("Addons_Active_Job", "Active job") : t("Addons_Last_Job", "Last job"));
		append(wrap, steps);
		var logText = A.pageData.log || "";
		append(wrap, section(t("Addons_Log_Tail", "Log"), [
			logText ? logNode(logText) : paragraph(t("Addons_No_Log_Yet", "The job hasn't produced output yet."), "addons-muted"),
			buttonRow([
				linkButton(t("Addons_Download_Log", "Download log"), "addons_log.cgi?job=" + encodeURIComponent(job.id), { className: "is-small" }),
				actionButton(t("Addons_Copy_Log", "Copy log"), { className: "is-small", onClick: function () { copyText(Array.isArray(logText) ? logText.join("\n") : logText, t("Addons_Copied", "Copied.")); } }),
				actionButton(t("Addons_Copy_Diagnostics", "Copy diagnostics"), { className: "is-small", onClick: function () { copyDiagnostics(); } })
			])
		]));
		var actions = [linkButton(t("Addons_Back", "Back"), viewHref("default", {}), { className: "is-quiet" })];
		if (jobIsActive(job) && job.cancel_safe === true) {
			actions.push(actionButton(t("Addons_Cancel", "Cancel"), { className: "is-danger", onClick: function () { cancelJob(job.id); } }));
		}
		if (job.state === "rollback_failed") {
			actions.push(linkButton(t("Addons_Open_Recovery", "Open recovery"), crossHref("settings", "recovery", {}), { className: "is-primary" }));
		} else if (job.state === "interrupted") {
			actions.push(linkButton(t("Addons_Review_Addon", "Review add-on"), crossHref("installed", "detail", { id: job.addon_id }), { className: "is-primary" }));
		} else if (job.state === "rolled_back" || job.state === "cancelled") {
			actions.push(actionButton(t("Addons_Retry", "Retry"), { className: "is-primary", onClick: function () { retryJob(job); } }));
		}
		append(wrap, buttonRow(actions, true));
		return wrap;
	}

	function logNode(log) {
		var pre = el("pre", "addons-log");
		setText(pre, Array.isArray(log) ? log.join("\n") : String(log));
		return pre;
	}

	function cancelJob(id) {
		if (!JOB_RE.test(id || "")) {
			return;
		}
		submitOperation("job.cancel", { id: id }, {
			onSuccess: function () {
				announce(t("Addons_Cancel_Requested", "Cancel requested"));
				loadPage(true);
			}
		});
	}

	function retryJob(job) {
		if (!job || !job.operation || !MUTATION_OPS[job.operation] || job.operation === "job.cancel" || job.operation === "reauth") {
			announce(t("Addons_Retry_Unavailable", "Retry isn't available for this job."));
			return;
		}
		var fields = { id: job.addon_id || "", version: job.version || "", idempotency_key: newIdempotencyKey() };
		if (job.operation === "rollback") {
			fields.version = "";
		}
		if (job.operation === "install" || job.operation === "update" || job.operation === "remove") {
			fields.consent = { permissions_hash: "", manifest_hash: "", typed: "", accepted: true };
		}
		submitOperation(job.operation, fields, {
			onSuccess: function () { announce(t("Addons_Retry_Queued", "Retry queued.")); }
		});
	}

	/* --------------------------------------------------------------------- */
	/* Settings                                                              */
	/* --------------------------------------------------------------------- */

	function renderSettings() {
		var route = A.route;
		if ((route.view === "setup" || route.view === "adopt" || route.view === "conflict" || route.view === "storage" || route.view === "entware-remove") && A.pageHook !== PAGE_HOOKS.entware) {
			return loadingState(t("Addons_Loading_Entware", "Checking Entware..."), 3);
		}
		if (!A.pageData && A.pageError) {
			return errorState(pageErrorTitle(t("Addons_Settings_Load_Error", "We couldn't load settings.")), function () { loadPage(true); });
		}
		if (!A.pageData || !A.state) {
			return loadingState(t("Addons_Loading_Settings", "Loading settings..."), 4);
		}
		if (route.view === "setup") {
			return viewSetup(route.params.step);
		}
		if (route.view === "adopt") {
			return viewAdopt();
		}
		if (route.view === "conflict") {
			return viewConflict();
		}
		if (route.view === "recovery") {
			return viewRecovery();
		}
		if (route.view === "advanced") {
			return viewAdvanced();
		}
		if (route.view === "safe-mode") {
			return viewSafeMode();
		}
		if (route.view === "diagnostics") {
			return viewDiagnostics();
		}
		if (route.view === "entware-remove") {
			return viewEntwareRemove();
		}
		if (route.view === "storage") {
			return viewStorage();
		}
		return viewSettingsHome();
	}

	function viewSettingsHome() {
		var wrap = el("div", "addons-stack");
		var s = settingsValues();
		append(wrap, pageHeader(t("Addons_Tab_Settings", "Settings"), t("Addons_Settings_Subtitle", "Settings are saved per section."), []));
		append(wrap, settingsUpdatesSection(s));
		append(wrap, settingsAdvancedSection(s));
		append(wrap, settingsEntwareSection());
		append(wrap, settingsNetworkSection(s));
		append(wrap, settingsSafeModeSection(s));
		append(wrap, settingsCatalogSection());
		append(wrap, settingsDiagnosticsSection());
		append(wrap, settingsAboutSection());
		return wrap;
	}

	function settingsUpdatesSection(s) {
		var box = section(t("Addons_Update_Settings", "Updates"), []);
		var channel = document.createElement("select");
		channel.className = "addons-select";
		["stable", "beta"].forEach(function (value) {
			var option = document.createElement("option");
			option.value = value;
			option.textContent = value.charAt(0).toUpperCase() + value.slice(1);
			channel.appendChild(option);
		});
		channel.value = s.channel;
		append(box, inputField(t("Addons_Channel", "Channel"), channel, t("Addons_Channel_Help", "Stable is recommended. Beta may include unreviewed catalog entries.")));
		var auto = document.createElement("select");
		auto.className = "addons-select";
		[["off", t("Addons_Auto_Off", "Off")], ["security", t("Addons_Auto_Security", "Security only")], ["all", t("Addons_Auto_All", "All curated")]].forEach(function (item) {
			var option = document.createElement("option");
			option.value = item[0];
			option.textContent = item[1];
			auto.appendChild(option);
		});
		auto.value = s.auto_update;
		append(box, inputField(t("Addons_Auto_Update", "Auto-update"), auto, t("Addons_Auto_Update_Help", "Automatic updates still require consent when permissions change.")));
		var refresh = document.createElement("input");
		refresh.type = "number";
		refresh.min = "1";
		refresh.max = "168";
		refresh.className = "addons-input";
		refresh.value = String(s.refresh_hours);
		append(box, inputField(t("Addons_Refresh_Hours", "Check for updates every (hours)"), refresh, ""));
		var gate = canMutate();
		append(box, buttonRow([
			actionButton(t("Addons_Save_Updates", "Save update settings"), {
				className: "is-primary",
				disabled: !gate.ok,
				reason: gate.ok ? "" : gate.reason,
				onClick: function (event, button) {
					var hours = number(refresh.value);
					if (hours < 1 || hours > 168) {
						announce(t("Addons_Invalid_Refresh", "Choose a refresh interval between 1 and 168 hours."));
						return;
					}
					submitOperation("settings.set", {
						settings: { channel: channel.value, auto_update: auto.value, refresh_hours: Math.round(hours) }
					}, { button: button, onSuccess: function () { loadPage(true); } });
				}
			})
		], true));
		return box;
	}

	function settingsAdvancedSection(s) {
		var raw = A.state ? (A.state.capabilities.raw || !s.advanced) : true;
		var box = section(t("Addons_Advanced_Mode", "Advanced mode"), [
			paragraph(s.advanced ? t("Addons_Advanced_On", "Advanced mode is on. Raw Entware packages are visible.") : t("Addons_Advanced_Off", "Raw Entware packages are hidden."), "addons-muted"),
			raw ? null : paragraph(t("Addons_Raw_Unavailable_Text", "This router build or the v1 API contract doesn't provide raw package management."), "addons-muted"),
			buttonRow([
				linkButton(s.advanced ? t("Addons_Manage_Advanced", "Open advanced settings") : t("Addons_Enable_Advanced", "Enable advanced mode"), viewHref("advanced", {}), {
					className: "is-primary is-small"
				})
			])
		]);
		return box;
	}

	function settingsNetworkSection(s) {
		var gate = canMutate();
		var box = section(t("Addons_Network_Exposure", "Network exposure"), [
			paragraph(s.allow_wan_exposure ? t("Addons_WAN_On", "WAN rules are allowed, but each add-on still needs its own permission and confirmation.") : t("Addons_WAN_Off", "WAN rules are disabled. WAN exposure is off by default."), "addons-muted")
		]);
		if (!s.allow_wan_exposure) {
			var typed = document.createElement("input");
			typed.type = "text";
			typed.className = "addons-input";
			typed.autocomplete = "off";
			append(box, inputField(t("Addons_Type_Allow", "Type ALLOW to enable WAN exposure"), typed, ""));
			var password = document.createElement("input");
			password.type = "password";
			password.className = "addons-input";
			password.autocomplete = "off";
			append(box, inputField(t("Addons_Password_Reauth", "Router password (re-authentication required)"), password, ""));
			append(box, buttonRow([
				actionButton(t("Addons_Enable_WAN", "Enable WAN exposure"), {
					className: "is-danger",
					disabled: !gate.ok,
					reason: gate.ok ? "" : gate.reason,
					onClick: function () {
						if (typed.value.trim().toUpperCase() !== "ALLOW") {
							typed.value = "";
							announce(t("Addons_Typed_Mismatch", "The confirmation phrase didn't match."));
							return;
						}
						doReauth(password.value, function (token) {
							password.value = "";
							submitOperation("settings.set", {
								settings: { allow_wan_exposure: true },
								reauth_token: token
							}, { onSuccess: function () { loadPage(true); } });
						}, function (error) {
							password.value = "";
							if (error && error.message) {
								announce(error.message);
							}
						});
					}
				})
			], true));
		} else {
			append(box, buttonRow([
				actionButton(t("Addons_Disable_WAN", "Turn off WAN exposure"), {
					className: "is-danger is-small",
					disabled: !gate.ok,
					reason: gate.ok ? "" : gate.reason,
					onClick: function () {
						submitOperation("settings.set", { settings: { allow_wan_exposure: false } }, { onSuccess: function () { loadPage(true); } });
					}
				})
			], true));
		}
		return box;
	}

	function settingsEntwareSection() {
		var s = A.state || normalizeState({});
		var gate = canMutate();
		var box = section(t("Addons_Entware", "Entware"), []);
		append(box, metaList([
			[t("Addons_State", "State"), s.entware.state],
			[t("Addons_Storage", "Storage"), s.storage.root],
			[t("Addons_Free_Label", "Free"), s.storage.free_bytes ? formatBytes(s.storage.free_bytes) : ""]
		]));
		var actions = [
			linkButton(t("Addons_Set_Up_Entware", "Set up Entware"), crossHref("settings", "setup", {}), { className: "is-small" }),
			linkButton(t("Addons_Change_Storage", "Change storage"), viewHref("storage", {}), { className: "is-small" }),
			linkButton(t("Addons_Remove_Entware", "Remove Entware"), viewHref("entware-remove", {}), { className: "is-danger is-small" })
		];
		if (s.entware.state === "ready" || s.entware.state === "degraded" || s.entware.state === "conflict") {
			actions.unshift(actionButton(t("Addons_Repair", "Repair"), {
				className: "is-small",
				disabled: !gate.ok,
				reason: gate.ok ? "" : gate.reason,
				onClick: function (event, button) {
					submitOperation("entware.repair", {}, { button: button, onSuccess: function () { loadState(false); } });
				}
			}));
		}
		append(box, buttonRow(actions));
		return box;
	}

	function settingsSafeModeSection(s) {
		var gate = canMutate();
		var box = section(t("Addons_Startup_Safe_Mode", "Startup and safe mode"), [
			paragraph(s.safe_mode ? t("Addons_Safe_Mode_On", "Safe mode is on. Managed services are stopped and won't start after boot until you resume.") : t("Addons_Safe_Mode_Off", "Managed services start normally."), "addons-muted")
		]);
		append(box, buttonRow([
			linkButton(s.safe_mode ? t("Addons_Resume_All", "Resume all") : t("Addons_Pause_All", "Pause all add-ons"), viewHref("safe-mode", {}), { className: "is-small" }),
			linkButton(t("Addons_Open_Recovery", "Open recovery"), viewHref("recovery", {}), { className: "is-quiet is-small" })
		]));
		return box;
	}

	function settingsCatalogSection() {
		var s = A.state || normalizeState({});
		var gate = canMutate();
		var box = section(t("Addons_Catalog", "Catalog"), []);
		append(box, metaList([
			[t("Addons_State", "State"), s.catalog.state],
			[t("Addons_Serial", "Serial"), s.catalog.serial === null ? "" : String(s.catalog.serial)],
			[t("Addons_Generated", "Generated"), s.catalog.generated ? formatDateTime(s.catalog.generated) : ""],
			[t("Addons_Last_Checked", "Last checked"), s.catalog.last_checked ? formatDateTime(s.catalog.last_checked) : ""],
			[t("Addons_Channel", "Channel"), s.settings.channel]
		]));
		append(box, buttonRow([
			actionButton(t("Addons_Refresh_Catalog", "Refresh catalog"), {
				className: "is-small",
				disabled: !gate.ok,
				reason: gate.ok ? "" : gate.reason,
				onClick: function (event, button) {
					submitOperation("catalog.refresh", {}, { button: button, onSuccess: function () { loadState(false); } });
				}
			})
		]));
		return box;
	}

	function settingsDiagnosticsSection() {
		return section(t("Addons_Diagnostics", "Diagnostics"), [
			paragraph(t("Addons_Diagnostics_About", "The support bundle never contains passwords, Wi-Fi keys, session tokens, or private keys. Review it before sharing."), "addons-muted"),
			buttonRow([
				linkButton(t("Addons_Download_Bundle", "Download support bundle"), viewHref("diagnostics", {}), { className: "is-primary is-small" }),
				actionButton(t("Addons_Copy_Summary", "Copy summary"), { className: "is-small", onClick: copyDiagnostics })
			])
		]);
	}

	function settingsAboutSection() {
		var s = A.state || normalizeState({});
		return section(t("Addons_About", "About"), [
			paragraph(t("Addons_About_Usb", "USB Application configures ASUS built-in apps such as AiDisk, media server, Samba, FTP, and Download Master. Add-ons installs community and Entware software from the Merlin catalog. They use separate installers and records.")),
			paragraph(t("Addons_About_Storage", "USB Application's change-storage can repoint /opt and hide Add-ons data. Use Add-ons > Settings > Change storage instead.")),
			metaList([
				[t("Addons_Manager_Version", "Manager version"), s.manager.version],
				[t("Addons_Menu", "Add-ons"), t("Addons_Version", "Version") + " 1"]
			])
		]);
	}

	function viewAdvanced() {
		var s = A.state || normalizeState({});
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Settings", "Settings"), href: viewHref("default", {}) },
			{ label: t("Addons_Advanced_Mode", "Advanced mode") }
		]));
		var h1 = el("h1", "addons-page-title", t("Addons_Advanced_Mode", "Advanced mode"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Advanced_About", "Advanced mode shows raw Entware packages. They are not reviewed by Merlin, can run root scripts, and are not rolled back. You'll confirm your password again before installing one."), "addons-page-subtitle"));
		append(wrap, section(t("Addons_Advanced_Changes", "What changes"), [
			list([
				t("Addons_Advanced_Change_1", "Raw Entware package browse and install become visible."),
				t("Addons_Advanced_Change_2", "Packages installed outside Add-ons can be managed with an explicit warning."),
				t("Addons_Advanced_Change_3", "Curated add-ons still follow the same signed permission review.")
			])
		]));
		var gate = canMutate();
		if (s.settings.advanced) {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_Advanced_On", "Advanced mode is on. Raw Entware packages are visible.")));
			append(wrap, buttonRow([
				linkButton(t("Addons_Back", "Back"), viewHref("default", {}), { className: "is-quiet" }),
				actionButton(t("Addons_Turn_Off_Advanced", "Turn off advanced mode"), {
					className: "is-danger",
					disabled: !gate.ok,
					reason: gate.ok ? "" : gate.reason,
					onClick: function () {
						showModal(t("Addons_Turn_Off_Advanced", "Turn off advanced mode"), paragraph(t("Addons_Advanced_Off_Confirm", "Turning off advanced mode hides raw packages. It doesn't remove any packages.")), [
							actionButton(t("Addons_Cancel", "Cancel"), { className: "is-quiet", onClick: closeModal }),
							actionButton(t("Addons_Turn_Off", "Turn off"), {
								className: "is-danger",
								onClick: function () {
									closeModal();
									submitOperation("advanced.disable", {}, { onSuccess: function () { loadPage(true); } });
								}
							})
						]);
					}
				})
			], true));
			return wrap;
		}
		if (!isSecure()) {
			append(wrap, el("div", "addons-msg is-danger", t("Addons_HTTPS_Password", "Password confirmation requires HTTPS. Open the router UI over HTTPS or use the command line.")));
		}
		var ack = checkbox(t("Addons_Advanced_Ack", "I understand that raw Entware packages are not reviewed by Merlin and are not rolled back."), { id: "addons-advanced-ack" });
		append(wrap, ack.wrap);
		var password = document.createElement("input");
		password.type = "password";
		password.className = "addons-input";
		password.autocomplete = "off";
		append(wrap, inputField(t("Addons_Password_Reauth", "Router password (re-authentication required)"), password, ""));
		append(wrap, buttonRow([
			linkButton(t("Addons_Cancel", "Cancel"), viewHref("default", {}), { className: "is-quiet" }),
			actionButton(t("Addons_Enable_Advanced", "Enable advanced mode"), {
				className: "is-primary",
				disabled: !gate.ok || !isSecure(),
				reason: !isSecure() ? t("Addons_HTTPS_Password", "Password confirmation requires HTTPS. Open the router UI over HTTPS or use the command line.") : (!gate.ok ? gate.reason : ""),
				onClick: function () {
					if (!ack.input.checked) {
						announce(t("Addons_Advanced_Ack_Required", "Acknowledge the risk before enabling advanced mode."));
						return;
					}
					doReauth(password.value, function (token) {
						password.value = "";
						submitOperation("advanced.enable", {
							reauth_token: token,
							consent: { permissions_hash: "", manifest_hash: "", typed: "", accepted: true }
						}, { onSuccess: function () { loadPage(true); loadState(false); } });
					}, function (error) {
						password.value = "";
						if (error && error.message) {
							announce(error.message);
						}
					});
				}
			})
		], true));
		return wrap;
	}

	function candidateKey(candidate) {
		return candidate.device || candidate.mount;
	}

	function entwareCandidateTable(ew) {
		var candidates = ew.candidates || [];
		if (!candidates.length) {
			return emptyState(t("Addons_No_Storage_Candidates", "No eligible USB storage was found"), t("Addons_Storage_Needed", "Connect a USB drive formatted as ext4, then refresh. New Entware setup requires ext4. Existing ext3 installations can be adopted."), []);
		}
		var selected = A.setupDisk;
		var hasSelected = false;
		candidates.forEach(function (candidate) {
			if (candidateKey(candidate) === selected) {
				hasSelected = true;
			}
		});
		if (!hasSelected) {
			selected = "";
			for (var i = 0; i < candidates.length; i++) {
				if (candidates[i].eligible) {
					selected = candidateKey(candidates[i]);
					break;
				}
			}
			A.setupDisk = selected;
		}
		var rows = candidates.map(function (candidate) {
			var radio = document.createElement("input");
			radio.type = "radio";
			radio.name = "addons-storage-candidate";
			radio.value = candidateKey(candidate);
			radio.checked = candidateKey(candidate) === A.setupDisk;
			radio.disabled = !candidate.eligible;
			radio.setAttribute("aria-label", candidate.mount || candidate.device || t("Addons_Storage", "Storage"));
			radio.addEventListener("change", function () {
				A.setupDisk = candidateKey(candidate);
			});
			return [
				radio,
				candidate.device,
				candidate.mount,
				candidate.fs,
				candidate.free_bytes ? formatBytes(candidate.free_bytes) : "",
				candidate.eligible ? t("Addons_Yes", "Yes") : t("Addons_No", "No"),
				candidate.reason || ""
			];
		});
		return table(
			["", t("Addons_Device", "Device"), t("Addons_Mount", "Mount"), t("Addons_Filesystem", "Filesystem"), t("Addons_Free_Label", "Free"), t("Addons_Eligible", "Eligible"), t("Addons_Reason", "Reason")],
			rows,
			t("Addons_Storage_Candidates", "Storage candidates")
		);
	}

	function viewSetup(step) {
		var s = A.state || normalizeState({});
		var ew = pageEntware();
		var entware = ew.entware || { state: s.entware.state };
		var safeStep = STEP_RE.test(step || "") ? step : "storage";
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Settings", "Settings"), href: viewHref("default", {}) },
			{ label: t("Addons_Set_Up_Entware", "Set up Entware") }
		]));
		var h1 = el("h1", "addons-page-title", t("Addons_Setup_Title", "Set up Entware") + " - " + t("Addons_Step", "Step") + " " + (["storage", "entware", "verify", "install"].indexOf(safeStep) + 1) + " " + t("Addons_Of", "of") + " 4");
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		var steps = el("ol", "addons-list");
		["storage", "entware", "verify", "install"].forEach(function (name) {
			var li = el("li", name === safeStep ? "addons-muted" : "", t("Addons_Setup_Step_" + name, name));
			append(steps, li);
		});
		append(wrap, steps);
		if (safeStep === "storage") {
			var storageText = s.storage.state === "ready"
				? t("Addons_Storage_Ready_Text", "A writable USB storage is ready. The manager will use the validated mount.")
				: t("Addons_Storage_Needed", "Connect a USB drive formatted as ext4, then refresh. New Entware setup requires ext4. Existing ext3 installations can be adopted.");
			var ack = checkbox(t("Addons_Storage_Ack", "I understand Entware will be installed on this drive. Back up important files first."), { id: "addons-setup-ack" });
			append(wrap, section(t("Addons_Storage", "Storage"), [
				paragraph(storageText),
				metaList([
					[t("Addons_State", "State"), s.storage.state],
					[t("Addons_Free_Label", "Free"), s.storage.free_bytes ? formatBytes(s.storage.free_bytes) : ""]
				]),
				entwareCandidateTable(ew),
				actionButton(t("Addons_Refresh", "Refresh"), { onClick: function () { loadPage(true); loadState(true); } })
			]));
			append(wrap, ack.wrap);
			append(wrap, buttonRow([
				linkButton(t("Addons_Cancel", "Cancel"), viewHref("default", {}), { className: "is-quiet" }),
				actionButton(t("Addons_Continue", "Continue"), {
					className: "is-primary",
					onClick: function () {
						if (!ack.input.checked) {
							announce(t("Addons_Storage_Ack_Required", "Acknowledge the write warning before continuing."));
							return;
						}
						if (!A.setupDisk && s.storage.state !== "ready") {
							announce(t("Addons_No_Storage_Candidates", "No eligible USB storage was found"));
							return;
						}
						navigate("settings", "setup", { step: "entware" }, false);
					}
				})
			], true));
		} else if (safeStep === "entware") {
			var conflict = entware.state === "conflict" || ew.downloadmaster === true;
			append(wrap, section(t("Addons_Entware_Check", "Entware check"), [
				paragraph(entware.state === "ready" ? t("Addons_Entware_Already", "Entware is already set up.") : conflict ? t("Addons_Entware_Conflict_Impact", "Download Master is using the Entware folder. Add-ons can't install on this drive.") : t("Addons_Entware_None", "No Entware installation was found. Continue to verify the signed bootstrap.")),
				metaList([
					[t("Addons_State", "State"), entware.state],
					[t("Addons_Version", "Version"), entware.version],
					[t("Addons_Packages", "Packages"), entware.packages === null ? "" : String(entware.packages)],
					[t("Addons_Storage", "Storage"), A.setupDisk]
				]),
				buttonRow([
					linkButton(t("Addons_Back", "Back"), viewHref("setup", { step: "storage" }), { className: "is-quiet" }),
					linkButton(t("Addons_Use_Existing", "Use an existing installation"), viewHref("adopt", {}), { className: "is-small" }),
					linkButton(t("Addons_Continue", "Continue"), viewHref("setup", { step: "verify" }), { className: "is-primary", disabled: conflict || entware.state === "ready", reason: conflict ? t("Addons_Entware_Conflict_Impact", "Download Master is using the Entware folder.") : "" })
				])
			]));
		} else if (safeStep === "verify") {
			append(wrap, section(t("Addons_Verify_Bootstrap", "Verify bootstrap"), [
				paragraph(t("Addons_Verify_Bootstrap_Text", "The manager verifies the signed bootstrap, architecture, size, and free space before writing. It never pipes a remote installer to a shell.")),
				paragraph(ew.bootstrap && ew.bootstrap.staged ? t("Addons_Bootstrap_Staged", "A signed bootstrap is staged; the manager verifies it server-side.") : t("Addons_Bootstrap_No_Metadata", "No signed bootstrap is staged in this build; the manager may download it from its configured source or return a precise error."), "addons-muted")
			]));
			var gate = canMutate();
			append(wrap, buttonRow([
				linkButton(t("Addons_Back", "Back"), viewHref("setup", { step: "entware" }), { className: "is-quiet" }),
				actionButton(t("Addons_Install_Entware", "Install Entware"), {
					className: "is-primary",
					disabled: !gate.ok || jobIsActive(s.job) || (!A.setupDisk && s.storage.state !== "ready"),
					reason: !gate.ok ? gate.reason : (jobIsActive(s.job) ? t("Addons_Busy_Job", "Another operation is running.") : (!A.setupDisk && s.storage.state !== "ready" ? t("Addons_No_Storage_Candidates", "No eligible USB storage was found") : "")),
					onClick: function (event, button) {
						submitOperation("entware.bootstrap", {}, {
							button: button,
							onSuccess: function (data) {
								if (data.job_id) {
									navigate("activity", "job", { job: data.job_id }, true);
								} else {
									navigate("settings", "setup", { step: "install" }, true);
								}
							}
						});
					}
				})
			], true));
		} else {
			var job = s.job;
			append(wrap, section(t("Addons_Install_Entware", "Install Entware"), [
				job ? jobCard(job) : paragraph(t("Addons_Setup_Waiting", "The install is a manager job. Start it from the previous step."), "addons-muted")
			]));
			append(wrap, buttonRow([
				linkButton(t("Addons_Back", "Back"), viewHref("setup", { step: "verify" }), { className: "is-quiet" }),
				linkButton(t("Addons_Open_Activity", "Open Activity"), crossHref("activity", "default", {}), { className: "is-small" })
			], true));
		}
		return wrap;
	}

	function viewAdopt() {
		var s = A.state || normalizeState({});
		var ew = pageEntware();
		var entware = ew.entware || { state: s.entware.state };
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Settings", "Settings"), href: viewHref("default", {}) },
			{ label: t("Addons_Adopt_Entware", "Adopt Entware") }
		]));
		var h1 = el("h1", "addons-page-title", t("Addons_Adopt_Entware", "Adopt Entware"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Adopt_About", "Adoption doesn't reinstall or delete packages. Existing packages stay external and locked until you explicitly manage them in advanced mode."), "addons-page-subtitle"));
		if (entware.state === "not_set_up") {
			append(wrap, emptyState(t("Addons_No_Entware_Found", "We didn't find an Entware installation on this drive."), "", [
				linkButton(t("Addons_Set_Up_New_Entware", "Set up new Entware"), viewHref("setup", { step: "storage" }), { className: "is-primary" }),
				actionButton(t("Addons_Rescan", "Rescan"), { onClick: function () { loadPage(true); loadState(true); } })
			]));
			return wrap;
		}
		if (entware.state === "unknown") {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_Adopt_Inspect", "The manager hasn't inspected this drive yet. Adoption will classify existing packages as external and locked.")));
		}
		if (entware.state === "ready") {
			append(wrap, el("div", "addons-msg is-info", t("Addons_Entware_Already", "Entware is already set up.")));
		}
		append(wrap, metaList([
			[t("Addons_State", "State"), entware.state],
			[t("Addons_Version", "Version"), entware.version],
			[t("Addons_Packages", "Packages"), entware.packages === null ? "" : String(entware.packages)],
			[t("Addons_Storage", "Storage"), s.storage.root],
			[t("Addons_Free_Label", "Free"), s.storage.free_bytes ? formatBytes(s.storage.free_bytes) : ""]
		]));
		append(wrap, el("div", "addons-msg is-warning", t("Addons_Adopt_Warning", "amtm and opkg must not run while this operation is in progress. The shared lock is best-effort where amtm doesn't honor it.")));
		var ack = checkbox(t("Addons_Adopt_Ack", "I understand existing packages will be classified as external and locked."), { id: "addons-adopt-ack" });
		append(wrap, ack.wrap);
		var gate = canMutate();
		append(wrap, buttonRow([
			linkButton(t("Addons_Cancel", "Cancel"), viewHref("default", {}), { className: "is-quiet" }),
			actionButton(t("Addons_Adopt", "Adopt Entware"), {
				className: "is-primary",
				disabled: !gate.ok,
				reason: gate.ok ? "" : gate.reason,
				onClick: function () {
					if (!ack.input.checked) {
						announce(t("Addons_Adopt_Ack_Required", "Acknowledge the classification before adopting."));
						return;
					}
					submitOperation("entware.adopt", {}, { onSuccess: function () { loadPage(true); } });
				}
			})
		], true));
		return wrap;
	}

	function viewConflict() {
		var s = A.state || normalizeState({});
		var ew = pageEntware();
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Settings", "Settings"), href: viewHref("default", {}) },
			{ label: t("Addons_Entware_Conflict", "Download Master conflict") }
		]));
		var h1 = el("h1", "addons-page-title", t("Addons_Entware_Conflict", "Download Master conflict"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Conflict_About", "Download Master uses the Entware folder, so Add-ons can't install Entware on this drive. Remove Download Master from USB Application first. This screen doesn't delete it or your files."), "addons-page-subtitle"));
		var indicators = ew.indicators.length ? ew.indicators : [t("Addons_Conflict_Indicator_Generic", "Download Master is using /opt")];
		append(wrap, section(t("Addons_Detected_Indicators", "Detected indicators"), [list(indicators.map(function (item) { return String(item); }))]));
		append(wrap, el("div", "addons-msg is-danger", t("Addons_Conflict_No_Override", "Install stays disabled during this conflict. There is no override.")));
		var actions = [
			linkButton(t("Addons_Keep_Download_Master", "Keep Download Master"), "APP_Installation.asp", { className: "is-primary" }),
			actionButton(t("Addons_Rescan", "Rescan"), { onClick: function () { loadPage(true); loadState(true); } })
		];
		if (s.entware.downloadmaster_url && safeHttpUrl(s.entware.downloadmaster_url)) {
			actions.push(linkButton(t("Addons_Open_Download_Master", "Open Download Master"), safeHttpUrl(s.entware.downloadmaster_url), { external: true }));
		} else {
			actions.push(linkButton(t("Addons_Open_Download_Master", "Open Download Master"), "", { disabled: true, reason: t("Addons_No_Web_Interface", "This add-on didn't declare a Web interface.") }));
		}
		append(wrap, buttonRow(actions));
		return wrap;
	}

	function viewRecovery() {
		var s = A.state || normalizeState({});
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Settings", "Settings"), href: viewHref("default", {}) },
			{ label: t("Addons_Recovery", "Recovery") }
		]));
		var h1 = el("h1", "addons-page-title", t("Addons_Recovery", "Recovery"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Recovery_About", "Some problems can be fixed here. A crashed manager, a failed rollback, or a damaged filesystem may need SSH."), "addons-page-subtitle"));
		var issues = [];
		if (s.manager.state !== "ok") {
			issues.push([t("Addons_Manager_Unavailable", "Manager unavailable"), t("Addons_Manager_Unavailable_Impact", "Installed add-ons may still be running. You can view the last known state but can't change anything here.")]);
		}
		if (s.job && (s.job.state === "rollback_failed" || s.job.state === "interrupted")) {
			issues.push([stateLabelForJob(s.job.state), s.job.state === "rollback_failed" ? t("Addons_Rollback_Failed_Impact", "Automatic recovery didn't finish. Don't retry. Export diagnostics and follow the recovery steps.") : t("Addons_Job_Interrupted_Impact", "The router restarted before the job finished. Review the add-on before trying again.")]);
		}
		if (s.storage.state !== "ready") {
			issues.push([t("Addons_Storage_Problem", "There's a storage problem"), t("Addons_Storage_Missing_Impact", "Reconnect the USB drive that holds Entware.")]);
		}
		if (s.entware.state === "conflict" || s.entware.state === "degraded") {
			issues.push([t("Addons_Entware", "Entware"), t("Addons_Repair_Entware_Help", "Repair checks the mount, permissions, manager directories, and package metadata. It doesn't remove packages.")]);
		}
		if (!issues.length) {
			append(wrap, emptyState(t("Addons_No_Recovery", "No recovery actions needed."), "", [linkButton(t("Addons_Back", "Back"), viewHref("default", {}))]));
		} else {
			issues.forEach(function (issue) {
				append(wrap, section(issue[0], [paragraph(issue[1])]));
			});
		}
		append(wrap, section(t("Addons_Health", "Health summary"), [
			metaList([
				[t("Addons_Manager", "Manager"), s.manager.state],
				[t("Addons_Storage", "Storage"), s.storage.state],
				[t("Addons_Entware", "Entware"), s.entware.state],
				[t("Addons_Catalog", "Catalog"), s.catalog.state],
				[t("Addons_Last_Job", "Last job"), s.job ? stateLabelForJob(s.job.state) : ""]
			])
		]));
		var gate = canMutate();
		var actions = [
			linkButton(t("Addons_Download_Bundle", "Download support bundle"), viewHref("diagnostics", {}), { className: "is-primary is-small" }),
			actionButton(t("Addons_Copy_CLI", "Copy CLI instructions"), { className: "is-small", onClick: function () { copyText(cliInstructions(), t("Addons_Copied", "Copied.")); } })
		];
		if (s.entware.state === "degraded" || s.entware.state === "conflict") {
			actions.push(actionButton(t("Addons_Repair_Entware", "Repair Entware"), {
				className: "is-small",
				disabled: !gate.ok,
				reason: gate.ok ? "" : gate.reason,
				onClick: function (event, button) {
					submitOperation("entware.repair", {}, { button: button, onSuccess: function () { loadState(false); } });
				}
			}));
		}
		append(wrap, buttonRow(actions));
		var resetBox = el("div", "addons-consent-box is-danger");
		append(resetBox, paragraph(t("Addons_Reset_About", "Resetting manager state doesn't delete packages or data, but it stops managed services, loses serials and history, and requires re-adoption. Type RESET to continue.")));
		var typed = document.createElement("input");
		typed.type = "text";
		typed.className = "addons-input";
		typed.autocomplete = "off";
		append(resetBox, inputField(t("Addons_Type_Reset", "Type RESET to confirm"), typed, ""));
		var resetPassword = document.createElement("input");
		resetPassword.type = "password";
		resetPassword.className = "addons-input";
		resetPassword.autocomplete = "off";
		append(resetBox, inputField(t("Addons_Password_Reauth", "Router password (re-authentication required)"), resetPassword, ""));
		append(resetBox, buttonRow([
			actionButton(t("Addons_Reset_State", "Reset manager state"), {
				className: "is-danger-solid",
				disabled: !gate.ok || jobIsActive(s.job),
				reason: !gate.ok ? gate.reason : (jobIsActive(s.job) ? t("Addons_Busy_Job", "Another operation is running.") : ""),
				onClick: function () {
					if (typed.value.trim().toUpperCase() !== "RESET") {
						typed.value = "";
						announce(t("Addons_Typed_Mismatch", "The confirmation phrase didn't match."));
						return;
					}
					doReauth(resetPassword.value, function (token) {
						resetPassword.value = "";
						submitOperation("state.reset", {
							reauth_token: token,
							consent: { permissions_hash: "", manifest_hash: "", typed: "RESET", accepted: true }
						}, { onSuccess: function () { loadPage(true); loadState(false); } });
					}, function (error) {
						resetPassword.value = "";
						if (error && error.message) {
							announce(error.message);
						}
					});
				}
			})
		], true));
		append(wrap, detailsBox(t("Addons_Advanced_Recovery", "Advanced recovery"), resetBox));
		return wrap;
	}

	function cliInstructions() {
		var s = A.state || normalizeState({});
		if (s.manager && s.manager.cli_instructions) {
			return String(s.manager.cli_instructions);
		}
		return t("Addons_CLI_Instructions", "Use the addon-manager CLI on the router. See the support runbook. The WebUI cannot run shell commands.");
	}

	function viewSafeMode() {
		var s = A.state || normalizeState({});
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Settings", "Settings"), href: viewHref("default", {}) },
			{ label: t("Addons_Pause_All", "Pause all add-ons") }
		]));
		var h1 = el("h1", "addons-page-title", t("Addons_Pause_All", "Pause all add-ons"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Pause_About", "Pausing stops all managed add-on services and removes their manager-owned firewall and DNS rules. It doesn't uninstall anything or delete your data. External packages, and raw software that starts outside the manager, may keep running."), "addons-page-subtitle"));
		append(wrap, section(t("Addons_What_Stops", "What stops"), [
			list([
				t("Addons_Pause_Stop_1", "Managed add-on services."),
				t("Addons_Pause_Stop_2", "Manager-owned firewall and DNS rules."),
				t("Addons_Pause_Stop_3", "Auto-start until you resume.")
			])
		]));
		append(wrap, section(t("Addons_What_Doesnt", "What doesn't change"), [
			list([
				t("Addons_Pause_Keep_1", "Program files, data, and backups."),
				t("Addons_Pause_Keep_2", "External packages and adopted Entware services started by rc.unslung or user scripts.")
			])
		]));
		var gate = canMutate();
		var actionLabel = s.settings.safe_mode ? t("Addons_Resume_All", "Resume all") : t("Addons_Pause_All", "Pause all add-ons");
		append(wrap, buttonRow([
			linkButton(t("Addons_Cancel", "Cancel"), viewHref("default", {}), { className: "is-quiet" }),
			actionButton(actionLabel, {
				className: s.settings.safe_mode ? "is-primary" : "is-danger",
				disabled: !gate.ok || jobIsActive(s.job),
				reason: !gate.ok ? gate.reason : (jobIsActive(s.job) ? t("Addons_Busy_Job", "Another operation is running.") : ""),
				onClick: function () {
					showModal(actionLabel, paragraph(s.settings.safe_mode ? t("Addons_Resume_Confirm", "Resume managed services in dependency order?") : t("Addons_Pause_Confirm", "Stop managed services and remove manager-owned firewall and DNS rules?")), [
						actionButton(t("Addons_Cancel", "Cancel"), { className: "is-quiet", onClick: closeModal }),
						actionButton(actionLabel, {
							className: "is-primary",
							onClick: function () {
								closeModal();
								submitOperation(s.settings.safe_mode ? "resume_all" : "pause_all", {}, { onSuccess: function () { loadPage(true); loadState(false); } });
							}
						})
					]);
				}
			})
		], true));
		return wrap;
	}

	function viewStorage() {
		var s = A.state || normalizeState({});
		var ew = pageEntware();
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Settings", "Settings"), href: viewHref("default", {}) },
			{ label: t("Addons_Change_Storage", "Change storage") }
		]));
		var h1 = el("h1", "addons-page-title", t("Addons_Change_Storage", "Change storage"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Storage_Change_About", "Changing storage copies verified releases, data, and backups to a new ext4 disk. It doesn't copy shared opkg packages or external packages, so an adopted installation may be incomplete on the new disk."), "addons-page-subtitle"));
		append(wrap, metaList([
			[t("Addons_State", "State"), s.storage.state],
			[t("Addons_Storage", "Storage"), s.storage.root],
			[t("Addons_Free_Label", "Free"), s.storage.free_bytes ? formatBytes(s.storage.free_bytes) : ""],
			[t("Addons_Total", "Total"), s.storage.total_bytes ? formatBytes(s.storage.total_bytes) : ""]
		]));
		append(wrap, section(t("Addons_Storage_Candidates", "Storage candidates"), [
			entwareCandidateTable(ew),
			actionButton(t("Addons_Rescan", "Rescan"), { className: "is-small", onClick: function () { loadPage(true); loadState(true); } })
		]));
		append(wrap, el("div", "addons-msg is-warning", t("Addons_Storage_Change_Warning", "USB Application's change-storage can repoint /opt and hide Add-ons data. Use this Add-ons flow instead.")));
		append(wrap, buttonRow([
			linkButton(t("Addons_Back", "Back"), viewHref("default", {}), { className: "is-quiet" }),
			linkButton(t("Addons_Change_Storage", "Change storage"), "", { disabled: true, reason: t("Addons_Storage_Change_Unsupported", "The v1 API contract doesn't define a change-storage operation. Use the Entware setup or the manager CLI.") })
		], true));
		return wrap;
	}

	function viewEntwareRemove() {
		var s = A.state || normalizeState({});
		var ew = pageEntware();
		var entware = ew.entware || { state: s.entware.state };
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Settings", "Settings"), href: viewHref("default", {}) },
			{ label: t("Addons_Remove_Entware", "Remove Entware") }
		]));
		var h1 = el("h1", "addons-page-title", t("Addons_Remove_Entware", "Remove Entware"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Remove_Entware_About", "This stops services and removes manager-owned files. Data and backups are kept by default. It never claims to delete every file."), "addons-page-subtitle"));
		append(wrap, metaList([
			[t("Addons_State", "State"), entware.state],
			[t("Addons_Version", "Version"), entware.version],
			[t("Addons_Packages", "Packages"), entware.packages === null ? "" : String(entware.packages)],
			[t("Addons_Storage", "Storage"), s.storage.root]
		]));
		append(wrap, section(t("Addons_Will_Remove", "What will be removed"), [
			list([
				t("Addons_Remove_Entware_Files", "Manager-owned Entware paths listed by the manager."),
				t("Addons_Remove_Entware_Rules", "Manager-owned firewall and DNS rules.")
			]),
			s.storage.root ? paragraph(bdi(s.storage.root), "addons-prewrap addons-muted") : null
		]));
		append(wrap, paragraph(t("Addons_Remove_Entware_Keep_Default", "The manager data directory and backups are kept by default in v1."), "addons-muted"));
		var typed = document.createElement("input");
		typed.type = "text";
		typed.className = "addons-input";
		typed.autocomplete = "off";
		append(wrap, inputField(t("Addons_Type_Remove_Entware", "Type REMOVE ENTWARE to confirm"), typed, ""));
		var password = document.createElement("input");
		password.type = "password";
		password.className = "addons-input";
		password.autocomplete = "off";
		append(wrap, inputField(t("Addons_Password_Reauth", "Router password (re-authentication required)"), password, ""));
		var gate = canMutate();
		append(wrap, buttonRow([
			linkButton(t("Addons_Cancel", "Cancel"), viewHref("default", {}), { className: "is-quiet" }),
			actionButton(t("Addons_Remove_Entware", "Remove Entware"), {
				className: "is-danger-solid",
				disabled: !gate.ok,
				reason: gate.ok ? "" : gate.reason,
				onClick: function () {
					if (typed.value.trim().toUpperCase() !== "REMOVE ENTWARE") {
						typed.value = "";
						announce(t("Addons_Typed_Mismatch", "The confirmation phrase didn't match."));
						return;
					}
					doReauth(password.value, function (token) {
						password.value = "";
						submitOperation("entware.remove", {
							reauth_token: token,
							consent: { permissions_hash: "", manifest_hash: "", typed: "REMOVE ENTWARE", accepted: true }
						}, { onSuccess: function () { loadState(false); } });
					}, function (error) {
						password.value = "";
						if (error && error.message) {
							announce(error.message);
						}
					});
				}
			})
		], true));
		return wrap;
	}

	function viewDiagnostics() {
		var s = A.state || normalizeState({});
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Settings", "Settings"), href: viewHref("default", {}) },
			{ label: t("Addons_Diagnostics", "Diagnostics") }
		]));
		var h1 = el("h1", "addons-page-title", t("Addons_Diagnostics", "Diagnostics"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, paragraph(t("Addons_Diagnostics_About", "The bundle never contains passwords, Wi-Fi keys, session tokens, or private keys. Review it before sharing."), "addons-page-subtitle"));
		append(wrap, section(t("Addons_Bundle_Contents", "Bundle contents"), [
			list([
				t("Addons_Bundle_1", "Firmware and model information."),
				t("Addons_Bundle_2", "Manager version and state schema."),
				t("Addons_Bundle_3", "Catalog serial and sanitized job logs."),
				t("Addons_Bundle_4", "Installed manifests and redacted configuration.")
			]),
			paragraph(t("Addons_Bundle_Limit", "Limit: 10 MiB or 60 seconds, whichever comes first."), "addons-muted")
		]));
		var gate = canMutate();
		var action = actionButton(t("Addons_Download_Bundle", "Download support bundle"), {
			className: "is-primary",
			disabled: A.managerDown || !gate.ok,
			reason: A.managerDown ? t("Addons_Manager_Unavailable_Reason", "The add-on manager isn't responding.") : (!gate.ok ? gate.reason : ""),
			onClick: function (event, button) {
				submitOperation("diagnostics.export", {}, {
					button: button,
					onSuccess: function (data) {
						if (data.job_id) {
							navigate("activity", "job", { job: data.job_id }, true);
						} else if (data.path) {
							addBanner("diag-ready", "info", t("Addons_Bundle_Created", "The support bundle was created on the router."), {
								details: codeText(String(data.path))
							});
							renderBanners();
							window.location.href = "addons_log.cgi?diagnostics=1";
						} else {
							addBanner("diag-ready", "info", t("Addons_Bundle_Not_Available", "The manager didn't return a downloadable bundle."));
							renderBanners();
						}
					}
				});
			}
		});
		append(wrap, buttonRow([
			action,
			actionButton(t("Addons_Copy_Summary", "Copy summary"), { className: "is-small", onClick: copyDiagnostics }),
			actionButton(t("Addons_Refresh", "Refresh"), { className: "is-small", onClick: function () { loadState(true); } })
		]));
		if (A.managerDown) {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_Limited_Bundle", "Manager unavailable: only a limited cached bundle can be generated. Use the command line for full diagnostics.")));
		}
		append(wrap, paragraph(t("Addons_Diagnostics_CLI", "If the browser can't read the last bundle, use the addon-manager CLI on the router."), "addons-muted"));
		append(wrap, buttonRow([linkButton(t("Addons_Back", "Back"), viewHref("default", {}), { className: "is-quiet" })]));
		return wrap;
	}

	function copyDiagnostics() {
		var s = A.state || normalizeState({});
		var lines = [
			t("Addons_Menu", "Add-ons"),
			t("Addons_Manager_Version", "Manager version") + ": " + s.manager.version,
			t("Addons_Manager", "Manager") + ": " + s.manager.state,
			t("Addons_Storage", "Storage") + ": " + s.storage.state + (s.storage.root ? " " + s.storage.root : ""),
			t("Addons_Entware", "Entware") + ": " + s.entware.state,
			t("Addons_Catalog", "Catalog") + ": " + s.catalog.state + " serial " + (s.catalog.serial === null ? "" : s.catalog.serial),
			t("Addons_Installed", "Installed") + ": " + s.addons.installed,
			t("Addons_Needs_Review", "Needs review") + ": " + s.addons.needs_review,
			t("Addons_Revoked", "Revoked") + ": " + s.addons.revoked,
			t("Addons_Last_Job", "Last job") + ": " + (s.job ? s.job.id + " " + s.job.state : "")
		];
		copyText(lines.join("\n"), t("Addons_Copied", "Copied."));
	}

	/* --------------------------------------------------------------------- */
	/* Raw Entware                                                           */
	/* --------------------------------------------------------------------- */

	function rawPackages() {
		if (A.pageData && A.pageData.packages && A.pageData.packages.length) {
			return A.pageData.packages;
		}
		if (A.pageData && A.pageData.raw_packages) {
			return (A.pageData.raw_packages || []).map(normalizePackage);
		}
		if (A.state && A.state.raw && Array.isArray(A.state.raw.packages)) {
			return A.state.raw.packages.map(normalizePackage);
		}
		return [];
	}

	function rawStatusText(pkg) {
		if (pkg.blocked || pkg.init_scripts) {
			return t("Addons_Raw_Blocked_Short", "This package is blocked.");
		}
		if (pkg.external && !pkg.managed) {
			return t("Addons_External_Locked", "External - locked");
		}
		if (pkg.managed) {
			return STATE_LABELS[pkg.state] || pkg.state || t("Addons_Installed", "Installed");
		}
		return t("Addons_Not_Installed", "Not installed");
	}

	function viewRawBrowse() {
		if (!A.state) {
			return loadingState(t("Addons_Checking_Status", "Checking status..."), 3);
		}
		var s = A.state;
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Tab_Discover", "Discover"), href: viewHref("default", {}) },
			{ label: t("Addons_Advanced_Packages", "Advanced Entware packages") }
		]));
		if (!s.settings.advanced) {
			append(wrap, pageHeader(t("Addons_Advanced_Packages", "Advanced Entware packages"), t("Addons_Raw_Gate", "Raw Entware packages are visible only after you enable advanced mode. They are not reviewed by Merlin."), [
				linkButton(t("Addons_Enable_Advanced", "Enable advanced mode"), crossHref("settings", "advanced", {}), { className: "is-primary" })
			]));
			return wrap;
		}
		if (!s.capabilities.raw) {
			append(wrap, emptyState(t("Addons_Raw_Unavailable", "Raw package management isn't available"), t("Addons_Raw_Unavailable_Text", "This router build or the v1 API contract doesn't provide raw package management."), [
				linkButton(t("Addons_Back", "Back"), viewHref("default", {}), { className: "is-quiet" })
			]));
			return wrap;
		}
		var h1 = el("h1", "addons-page-title", t("Addons_Advanced_Packages", "Advanced Entware packages"));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, el("div", "addons-msg is-danger", t("Addons_Raw_Warning", "Unverified Entware packages. Not reviewed by Merlin. No rollback.")));
		var packages = rawPackages();
		append(wrap, buttonRow([
			actionButton(t("Addons_Refresh_Package_List", "Refresh package list"), {
				className: "is-small",
				onClick: function () { loadPage(true); }
			})
		]));
		if (!packages.length) {
			append(wrap, emptyState(t("Addons_No_Package_List", "No package list yet"), t("Addons_No_Package_List_Text", "Refresh the package list after Entware is set up."), [
				linkButton(t("Addons_Back", "Back"), viewHref("default", {}), { className: "is-quiet" })
			]));
			return wrap;
		}
		var rows = packages.map(function (pkg) {
			var name = el("a", "addons-inline-link", pkg.name);
			name.href = viewHref("raw-detail", { package: pkg.name });
			var ownership = pkg.external ? t("Addons_External", "External") : pkg.managed ? t("Addons_Managed", "Managed") : t("Addons_Not_Installed", "Not installed");
			var status = el("span", "", rawStatusText(pkg));
			if (pkg.blocked) {
				append(status, document.createTextNode(" "));
				append(status, el("span", "addons-badge addons-badge-revoked", t("Addons_Blocked", "Blocked")));
			}
			if (pkg.init_scripts) {
				append(status, document.createTextNode(" "));
				append(status, el("span", "addons-badge addons-badge-review", t("Addons_Init_Scripts", "init scripts")));
			}
			return [name, pkg.version, pkg.size ? formatBytes(pkg.size) : "", ownership, status, linkButton(t("Addons_Details", "Details"), viewHref("raw-detail", { package: pkg.name }), { className: "is-quiet is-small" })];
		});
		append(wrap, table([t("Addons_Name", "Name"), t("Addons_Version", "Version"), t("Addons_Size", "Size"), t("Addons_Ownership", "Ownership"), t("Addons_Status", "Status"), t("Addons_Actions", "Actions")], rows, t("Addons_Advanced_Packages", "Advanced Entware packages")));
		return wrap;
	}

	function rawInstallAllowed(pkg) {
		return !(pkg.blocked || pkg.init_scripts);
	}

	function viewRawDetail(name) {
		if (!A.state) {
			return loadingState(t("Addons_Checking_Status", "Checking status..."), 3);
		}
		var s = A.state;
		var wrap = el("div", "addons-stack");
		append(wrap, breadcrumb([
			{ label: t("Addons_Advanced_Packages", "Advanced Entware packages"), href: viewHref("raw", {}) },
			{ label: t("Addons_Details", "Details") }
		]));
		if (!s.settings.advanced) {
			append(wrap, emptyState(t("Addons_Advanced_Off", "Raw Entware packages are hidden."), t("Addons_Raw_Gate", "Raw Entware packages are visible only after you enable advanced mode. They are not reviewed by Merlin."), [
				linkButton(t("Addons_Enable_Advanced", "Enable advanced mode"), crossHref("settings", "advanced", {}), { className: "is-primary" })
			]));
			return wrap;
		}
		if (!s.capabilities.raw) {
			append(wrap, emptyState(t("Addons_Raw_Unavailable", "Raw package management isn't available"), t("Addons_Raw_Unavailable_Text", "This router build or the v1 API contract doesn't provide raw package management."), [
				linkButton(t("Addons_Back", "Back"), viewHref("raw", {}), { className: "is-quiet" })
			]));
			return wrap;
		}
		if (!PACKAGE_RE.test(name || "")) {
			append(wrap, emptyState(t("Addons_Package_Not_Available", "This package isn't available."), "", [linkButton(t("Addons_Back", "Back"), viewHref("raw", {}))]));
			return wrap;
		}
		var pkg = findPackage(name);
		if (!pkg) {
			append(wrap, emptyState(t("Addons_Package_Not_Available", "This package isn't available."), t("Addons_No_Package_List_Text", "Refresh the package list after Entware is set up."), [linkButton(t("Addons_Back", "Back"), viewHref("raw", {}))]));
			return wrap;
		}
		var h1 = el("h1", "addons-page-title", pkg.name);
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, buttonRow([
			el("span", "addons-badge addons-badge-unverified", t("Addons_Unverified_Entware", "Unverified Entware package")),
			el("span", "addons-chip", pkg.external ? t("Addons_External", "External") : pkg.managed ? t("Addons_Managed", "Managed") : t("Addons_Not_Installed", "Not installed"))
		]));
		append(wrap, metaList([
			[t("Addons_Version", "Version"), pkg.version],
			[t("Addons_Size", "Size"), pkg.size ? formatBytes(pkg.size) : ""],
			[t("Addons_Status", "Status"), rawStatusText(pkg)],
			[t("Addons_Source", "Source"), pkg.source]
		]));
		append(wrap, el("div", "addons-msg is-danger", t("Addons_Raw_Package_Warning", "This package is not reviewed by Merlin. Its install scripts run as root and can change anything on the router. There is no rollback. Only continue if you trust the package source.")));
		if (pkg.blocked || pkg.init_scripts) {
			append(wrap, el("div", "addons-msg is-danger", pkg.blocked_reason || t("Addons_Raw_Blocked", "This package installs an init script under /opt/etc/init.d or fails a safety check. It is blocked in v1.")));
		}
		if (pkg.ipk_sha256) {
			append(wrap, detailsBox(t("Addons_Details", "Details"), codeText(pkg.ipk_sha256)));
		}
		var actions = [linkButton(t("Addons_Back", "Back"), viewHref("raw", {}), { className: "is-quiet" })];
		if (pkg.external && !pkg.managed) {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_External_Manage_About", "amtm or the command line installed this package. Add-ons has no install record or rollback for it. Updating or removing it here may conflict with amtm.")));
			actions.push(linkButton(t("Addons_Manage_External", "Manage external package"), viewHref("raw-install", { package: pkg.name, mode: "manage" }), { className: "is-primary" }));
		} else if (pkg.external && pkg.managed) {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_External_Managed", "This package is externally managed. Add-ons has no rollback for it. Stop managing it to return it to the locked external group.")));
			actions.push(linkButton(t("Addons_Unmanage_External", "Stop managing"), viewHref("raw-install", { package: pkg.name, mode: "unmanage" }), { className: "is-primary" }));
			actions.push(linkButton(t("Addons_Remove_Unverified", "Remove unverified package"), viewHref("raw-install", { package: pkg.name, mode: "remove" }), { className: "is-danger" }));
		} else if (pkg.managed) {
			actions.push(linkButton(t("Addons_Update", "Update"), viewHref("raw-install", { package: pkg.name, version: pkg.version }), { className: "is-primary", disabled: !rawInstallAllowed(pkg), reason: !rawInstallAllowed(pkg) ? t("Addons_Raw_Blocked_Short", "This package is blocked.") : "" }));
			actions.push(linkButton(t("Addons_Remove", "Remove"), viewHref("raw-install", { package: pkg.name, version: pkg.version, mode: "remove" }), { className: "is-danger" }));
		} else {
			actions.push(linkButton(t("Addons_Install_Unverified", "Install unverified package"), viewHref("raw-install", { package: pkg.name, version: pkg.version }), { className: "is-danger", disabled: !rawInstallAllowed(pkg), reason: !rawInstallAllowed(pkg) ? t("Addons_Raw_Blocked_Short", "This package is blocked.") : "" }));
		}
		append(wrap, buttonRow(actions, true));
		return wrap;
	}

	function viewRawConsent(name, version) {
		if (!A.state) {
			return loadingState(t("Addons_Checking_Status", "Checking status..."), 3);
		}
		var s = A.state;
		var mode = A.route.params.mode;
		if (mode !== "remove" && mode !== "manage" && mode !== "unmanage") {
			mode = "install";
		}
		var wrap = el("div", "addons-stack");
		var heading = mode === "remove" ? t("Addons_Remove_Unverified", "Remove unverified package")
			: mode === "manage" ? t("Addons_Manage_External", "Manage external package")
				: mode === "unmanage" ? t("Addons_Unmanage_External", "Stop managing external package")
					: t("Addons_Install_Unverified", "Install unverified package");
		append(wrap, breadcrumb([
			{ label: t("Addons_Advanced_Packages", "Advanced Entware packages"), href: viewHref("raw", {}) },
			{ label: heading }
		]));
		if (!s.settings.advanced) {
			append(wrap, emptyState(t("Addons_Advanced_Off", "Raw Entware packages are hidden."), "", [linkButton(t("Addons_Enable_Advanced", "Enable advanced mode"), crossHref("settings", "advanced", {}), { className: "is-primary" })]));
			return wrap;
		}
		if (!s.capabilities.raw) {
			append(wrap, emptyState(t("Addons_Raw_Unavailable", "Raw package management isn't available"), t("Addons_Raw_Unavailable_Text", "This router build or the v1 API contract doesn't provide raw package management."), [
				linkButton(t("Addons_Back", "Back"), viewHref("raw", {}), { className: "is-quiet" })
			]));
			return wrap;
		}
		if (!PACKAGE_RE.test(name || "")) {
			append(wrap, emptyState(t("Addons_Package_Not_Available", "This package isn't available."), "", [linkButton(t("Addons_Back", "Back"), viewHref("raw", {}))]));
			return wrap;
		}
		var pkg = findPackage(name);
		if (!pkg) {
			append(wrap, emptyState(t("Addons_Package_Not_Available", "This package isn't available."), t("Addons_No_Package_List_Text", "Refresh the package list after Entware is set up."), [linkButton(t("Addons_Back", "Back"), viewHref("raw", {}))]));
			return wrap;
		}
		if (mode === "install" && pkg.managed) {
			heading = t("Addons_Update", "Update");
		}
		if (mode === "install" && pkg.external && !pkg.managed) {
			append(wrap, emptyState(t("Addons_External_Locked", "External - locked"), t("Addons_External_Manage_About", "amtm or the command line installed this package. Add-ons has no install record or rollback for it."), [
				linkButton(t("Addons_Manage_External", "Manage external package"), viewHref("raw-install", { package: pkg.name, mode: "manage" }), { className: "is-primary" }),
				linkButton(t("Addons_Back", "Back"), viewHref("raw-detail", { package: pkg.name }), { className: "is-quiet" })
			]));
			return wrap;
		}
		if (mode === "remove" && !pkg.managed) {
			append(wrap, emptyState(t("Addons_External_Locked", "External - locked"), t("Addons_External_Manage_About", "amtm or the command line installed this package. Add-ons has no install record or rollback for it."), [
				linkButton(t("Addons_Manage_External", "Manage external package"), viewHref("raw-install", { package: pkg.name, mode: "manage" }), { className: "is-primary" }),
				linkButton(t("Addons_Back", "Back"), viewHref("raw-detail", { package: pkg.name }), { className: "is-quiet" })
			]));
			return wrap;
		}
		if ((mode === "manage" || mode === "unmanage") && !pkg.external) {
			append(wrap, emptyState(t("Addons_External_Locked", "External - locked"), t("Addons_External_Manage_About", "amtm or the command line installed this package. Add-ons has no install record or rollback for it."), [
				linkButton(t("Addons_Back", "Back"), viewHref("raw-detail", { package: pkg.name }), { className: "is-quiet" })
			]));
			return wrap;
		}
		if (mode === "manage" && pkg.managed) {
			append(wrap, emptyState(t("Addons_Already_Managed", "This package is already managed by Add-ons."), "", [
				linkButton(t("Addons_Back", "Back"), viewHref("raw-detail", { package: pkg.name }), { className: "is-quiet" })
			]));
			return wrap;
		}
		if (mode === "unmanage" && !pkg.managed) {
			append(wrap, emptyState(t("Addons_Not_Managed", "This package isn't managed by Add-ons."), "", [
				linkButton(t("Addons_Back", "Back"), viewHref("raw-detail", { package: pkg.name }), { className: "is-quiet" })
			]));
			return wrap;
		}
		var chosen = VERSION_RE.test(version || "") ? version : pkg.version;
		var h1 = el("h1", "addons-page-title", heading + " " + pkg.name + (chosen ? " " + chosen : ""));
		h1.id = "addons-view-title";
		h1.tabIndex = -1;
		append(wrap, h1);
		append(wrap, buttonRow([
			el("span", "addons-badge addons-badge-unverified", t("Addons_Unverified_Entware", "Unverified Entware package")),
			el("span", "addons-chip", pkg.external ? t("Addons_External", "External") : pkg.managed ? t("Addons_Managed", "Managed") : t("Addons_Not_Installed", "Not installed"))
		]));
		append(wrap, metaList([
			[t("Addons_Version", "Version"), chosen],
			[t("Addons_Size", "Size"), pkg.size ? formatBytes(pkg.size) : ""],
			[t("Addons_Source", "Source"), pkg.source]
		]));
		append(wrap, el("div", "addons-msg is-danger", mode === "remove"
			? t("Addons_Raw_Remove_Warning", "Removing an unverified package runs its maintainer scripts as root. There is no rollback. Only continue if you trust the package source.")
			: mode === "manage" || mode === "unmanage"
				? t("Addons_External_Manage_About", "amtm or the command line installed this package. Add-ons has no install record or rollback for it. Updating or removing it here may conflict with amtm.")
				: t("Addons_Raw_Package_Warning", "This package is not reviewed by Merlin. Its install scripts run as root and can change anything on the router. There is no rollback. Only continue if you trust the package source.")));
		if ((mode === "install") && !rawInstallAllowed(pkg)) {
			append(wrap, el("div", "addons-msg is-danger", pkg.blocked_reason || t("Addons_Raw_Blocked", "This package installs an init script under /opt/etc/init.d or fails a safety check. It is blocked in v1.")));
		}
		if (mode === "install" && !pkg.ipk_sha256) {
			append(wrap, el("div", "addons-msg is-warning", t("Addons_Raw_No_Hash", "This package list doesn't provide a pinned .ipk hash. The manager may refuse the operation until it is pinned.")));
		}
		var typed = (mode === "manage" || mode === "unmanage") ? "MANAGE" : "RAW";
		var consent = consentGate({
			ackLabel: mode === "remove" ? t("Addons_Raw_Remove_Ack", "I understand this removes an unverified package without rollback.")
				: mode === "manage" || mode === "unmanage" ? t("Addons_External_Manage_Ack", "I understand Add-ons has no install record or rollback for this package and amtm may still manage it.")
					: t("Addons_Raw_Ack", "I understand this package is unverified, runs root scripts, and has no rollback."),
			typed: typed,
			reauth: true,
			forceReauth: true,
			danger: true,
			submitLabel: heading,
			onSubmit: function (consentValue, token) {
				if (mode === "install" && !rawInstallAllowed(pkg)) {
					announce(t("Addons_Raw_Blocked_Short", "This package is blocked."));
					return;
				}
				var op = mode === "remove" ? "raw.remove"
					: mode === "manage" ? "external.manage"
						: mode === "unmanage" ? "external.unmanage"
							: pkg.managed ? "raw.update" : "raw.install";
				var fields = {
					name: pkg.name,
					reauth_token: token,
					consent: consentValue
				};
				if ((op === "raw.install" || op === "raw.update") && pkg.ipk_sha256) {
					fields.ipk_sha256 = pkg.ipk_sha256;
				}
				submitOperation(op, fields, {
					onSuccess: function () {
						announce(t("Addons_Raw_Queued", "Raw package operation queued."));
						loadPage(true);
					}
				});
			}
		});
		append(wrap, consent.node);
		append(wrap, buttonRow([linkButton(t("Addons_Cancel", "Cancel"), viewHref("raw-detail", { package: pkg.name }), { className: "is-quiet" })], true));
		return wrap;
	}

	/* --------------------------------------------------------------------- */
	/* External interface and clipboard                                      */
	/* --------------------------------------------------------------------- */

	function externalInterfaceLink(addon, label) {
		var ui = addon && addon.ui ? addon.ui : null;
		if (!ui || ui.type !== "external" || !ui.url_template) {
			return null;
		}
		var url = String(ui.url_template);
		if (url.indexOf("{{") !== -1 || !safeHttpUrl(url)) {
			return null;
		}
		var link = linkButton(label || t("Addons_Open_Interface", "Open interface"), url, { external: true, className: "is-small" });
		link.addEventListener("click", function (event) {
			var key = "addons-external-warn-" + (addon.id || addon.name);
			var seen = false;
			try {
				seen = window.sessionStorage.getItem(key) === "1";
			} catch (e) {
				seen = false;
			}
			if (seen) {
				return;
			}
			event.preventDefault();
			var body = el("div");
			append(body, paragraph(t("Addons_External_Warning", "You're leaving the router's interface. This page is served by the add-on. It may have its own security and privacy practices, and the router can't control it.")));
			if (url.substring(0, 5) !== "https") {
				append(body, el("div", "addons-msg is-warning", t("Addons_External_HTTP", "This interface isn't encrypted. Don't enter sensitive information unless you trust the add-on and your network.")));
			}
			showModal(t("Addons_External_Interface", "External interface"), body, [
				actionButton(t("Addons_Cancel", "Cancel"), { className: "is-quiet", onClick: closeModal }),
				actionButton(t("Addons_Open_Interface", "Open interface"), {
					className: "is-primary",
					onClick: function () {
						try {
							window.sessionStorage.setItem(key, "1");
						} catch (e) {
							/* ignore */
						}
						closeModal();
						window.open(url, "_blank", "noopener,noreferrer");
					}
				})
			]);
		});
		return link;
	}

	function copyText(text, message) {
		var value = String(text || "");
		if (navigator.clipboard && typeof navigator.clipboard.writeText === "function") {
			navigator.clipboard.writeText(value).then(function () {
				announce(message || t("Addons_Copied", "Copied."));
			}, function () {
				fallbackCopy(value, message);
			});
		} else {
			fallbackCopy(value, message);
		}
	}

	function fallbackCopy(value, message) {
		var area = document.createElement("textarea");
		area.value = value;
		area.setAttribute("readonly", "readonly");
		area.style.position = "fixed";
		area.style.left = "-9999px";
		document.body.appendChild(area);
		area.select();
		try {
			document.execCommand("copy");
			announce(message || t("Addons_Copied", "Copied."));
		} catch (e) {
			announce(t("Addons_Copy_Failed", "Couldn't copy. Select the text manually."));
		}
		document.body.removeChild(area);
	}

	/* --------------------------------------------------------------------- */
	/* Modal                                                                 */
	/* --------------------------------------------------------------------- */

	function showModal(title, body, actions) {
		closeModal();
		var backdrop = el("div", "addons-modal-backdrop");
		backdrop.id = "addons-modal-backdrop";
		var modal = el("div", "addons-modal");
		modal.setAttribute("role", "dialog");
		modal.setAttribute("aria-modal", "true");
		modal.setAttribute("aria-labelledby", "addons-modal-title");
		var h2 = el("h2", "", title);
		h2.id = "addons-modal-title";
		h2.tabIndex = -1;
		append(modal, h2);
		append(modal, nodeOrText(body));
		var row = el("div", "addons-btn-row");
		(actions || []).forEach(function (action) {
			append(row, action);
		});
		append(modal, row);
		append(backdrop, modal);
		document.body.appendChild(backdrop);
		A.modal = { backdrop: backdrop, previous: document.activeElement };
		backdrop.addEventListener("keydown", function (event) {
			if (event.key === "Escape") {
				event.preventDefault();
				closeModal();
			}
			if (event.key === "Tab") {
				trapFocus(event, modal);
			}
		});
		h2.focus();
	}

	function trapFocus(event, container) {
		var focusable = container.querySelectorAll("a[href], button:not([disabled]), input:not([disabled]), select:not([disabled]), textarea:not([disabled]), [tabindex]:not([tabindex='-1'])");
		if (!focusable.length) {
			return;
		}
		var first = focusable[0];
		var last = focusable[focusable.length - 1];
		if (event.shiftKey && document.activeElement === first) {
			event.preventDefault();
			last.focus();
		} else if (!event.shiftKey && document.activeElement === last) {
			event.preventDefault();
			first.focus();
		}
	}

	function closeModal() {
		if (!A.modal) {
			return;
		}
		var previous = A.modal.previous;
		if (A.modal.backdrop && A.modal.backdrop.parentNode) {
			A.modal.backdrop.parentNode.removeChild(A.modal.backdrop);
		}
		A.modal = null;
		if (previous && previous.focus) {
			previous.focus();
		}
	}

	function confirmDiscard(callback) {
		showModal(t("Addons_Discard_Title", "Discard unsaved changes?"), paragraph(t("Addons_Discard_Text", "Your changes on this page haven't been saved.")), [
			actionButton(t("Addons_Cancel", "Cancel"), { className: "is-quiet", onClick: closeModal }),
			actionButton(t("Addons_Discard", "Discard"), {
				className: "is-danger",
				onClick: function () {
					A.dirty = false;
					closeModal();
					callback();
				}
			})
		]);
	}

	/* --------------------------------------------------------------------- */
	/* Polling                                                               */
	/* --------------------------------------------------------------------- */

	function loadState(force) {
		if (A.sessionExpired || A.stateInFlight) {
			return;
		}
		A.stateInFlight = true;
		getJSON("addons_state", null, function (result) {
			A.stateInFlight = false;
			if (result.error === "session") {
				return;
			}
			if (result.error) {
				A.stateFailures++;
				A.stateError = { kind: result.error, code: result.code || "", message: result.message || "" };
				A.offline = result.error === "network" || result.error === "timeout";
				if (result.code === "E_UNAVAILABLE" || A.stateFailures >= 3) {
					A.managerDown = true;
				}
				render(false);
				scheduleState();
				return;
			}
			if (!result.data || typeof result.data !== "object" || !result.data.manager) {
				A.gated = true;
				renderGated();
				return;
			}
			A.stateFailures = 0;
			A.offline = false;
			var previousJob = A.state && A.state.job ? A.state.job.id : "";
			A.state = normalizeState(result.data);
			A.stateAt = Date.now();
			A.managerDown = A.state.manager.state === "unavailable" || A.state.manager.state === "restarting";
			if (A.state.job && A.state.job.id !== previousJob && (A.page === "activity" || A.route.view === "job")) {
				loadPage(false);
			}
			render(false);
			scheduleState();
			scheduleJob(true);
		});
	}

	function loadPage(force) {
		if (A.sessionExpired) {
			return;
		}
		var hook = pageHookForRoute();
		if (!hook) {
			return;
		}
		var extra = null;
		if (A.page === "activity" && A.route.view === "job" && JOB_RE.test(A.route.params.job || "")) {
			extra = { id: A.route.params.job };
		} else if (hook === PAGE_HOOKS.detail && ID_RE.test(A.route.params.id || "")) {
			extra = { id: A.route.params.id };
		} else if (hook === PAGE_HOOKS.discover && (A.route.view === "detail" || A.route.view === "install") && ID_RE.test(A.route.params.id || "")) {
			extra = { id: A.route.params.id };
		}
		if (A.pageInFlight) {
			A.pendingPage = true;
			return;
		}
		A.pageHook = hook;
		A.pageInFlight = true;
		getJSON(hook, extra, function (result) {
			A.pageInFlight = false;
			var afterPage = function () {
				if (A.pendingPage) {
					A.pendingPage = false;
					setTimeout(function () { loadPage(false); }, 0);
				}
			};
			if (result.error === "session") {
				return;
			}
			if (result.error) {
				if (A.page === "activity" && result.code === "E_NOT_FOUND") {
					A.pageError = null;
					A.pageData = { job: null, log: [], queue: [], history: [] };
					A.pageAt = Date.now();
					render(!viewHasFocus());
					afterPage();
					return;
				}
				A.pageError = { kind: result.error, code: result.code || "", message: result.message || "" };
				A.offline = result.error === "network" || result.error === "timeout";
				render(false);
				afterPage();
				return;
			}
			A.pageError = null;
			A.offline = false;
			A.pageData = normalizePage(result.data, hook);
			A.pageAt = Date.now();
			if (A.page === "activity") {
				A.jobData = A.pageData;
				if (A.pageData.job) {
					A.state = A.state || normalizeState({});
					if (!jobIsActive(A.state.job) || A.state.job.id === A.pageData.job.id) {
						A.state.job = A.pageData.job;
					}
				}
			}
			render(!viewHasFocus());
			afterPage();
		});
	}

	function scheduleState() {
		clearTimeout(A.stateTimer);
		if (A.sessionExpired) {
			return;
		}
		var delay = 30000;
		if (A.stateFailures) {
			delay = Math.min(30000, 4000 * Math.pow(2, A.stateFailures - 1));
		}
		var jitter = Math.floor(Math.random() * 500);
		A.stateTimer = setTimeout(function () {
			loadState(false);
		}, delay + jitter);
	}

	function scheduleJob(immediate) {
		clearTimeout(A.jobTimer);
		if (A.sessionExpired) {
			return;
		}
		var job = activeJob();
		if (!jobIsActive(job)) {
			return;
		}
		var delay = document.hidden ? 30000 : 2000;
		if (!immediate && A.jobFailures) {
			delay = Math.min(30000, 4000 * Math.pow(2, A.jobFailures - 1));
		}
		if (immediate) {
			delay = 0;
		}
		var jitter = Math.floor(Math.random() * 500);
		A.jobTimer = setTimeout(function () {
			loadJob();
		}, delay + jitter);
	}

	function loadJob() {
		if (A.sessionExpired || A.jobInFlight) {
			return;
		}
		var target = A.route.view === "job" && JOB_RE.test(A.route.params.job || "") ? A.route.params.job : "";
		if (!target && A.state && A.state.job && jobIsActive(A.state.job) && JOB_RE.test(A.state.job.id || "")) {
			target = A.state.job.id;
		}
		A.jobInFlight = true;
		getJSON("addons_job", target ? { id: target } : null, function (result) {
			A.jobInFlight = false;
			if (result.error === "session") {
				return;
			}
			if (result.error) {
				A.jobFailures++;
				A.managerDown = A.jobFailures >= 3;
				render(false);
				scheduleJob(false);
				return;
			}
			A.jobFailures = 0;
			A.jobData = normalizeJobData(result.data);
			if (A.jobData.job) {
				A.state = A.state || normalizeState({});
				A.state.job = A.jobData.job;
				if (A.jobData.job.state === "unavailable") {
					A.managerDown = true;
				}
			}
			if (A.page === "activity" || A.route.view === "job") {
				if (!viewHasFocus()) {
					renderView();
				}
			}
			renderJobPill();
			if (!jobIsActive(A.jobData.job)) {
				loadPage(!viewHasFocus());
				loadState(false);
				return;
			}
			scheduleJob(false);
		});
	}

	function stopTimers() {
		clearTimeout(A.stateTimer);
		clearTimeout(A.jobTimer);
		clearTimeout(A.jobKeepTimer);
	}

	function wireWindow() {
		window.addEventListener("popstate", function () {
			A.route = parseRoute();
			A.banners = [];
			A.dirty = false;
			if (A.navDepth > 0) {
				A.navDepth--;
			}
			render(true);
			if (A.route.view === "job") {
				loadPage(false);
			}
			focusView();
		});
		window.addEventListener("pageshow", function () {
			if (A.stateAt && (Date.now() - A.stateAt) > 30000) {
				loadState(false);
			}
		});
		document.addEventListener("visibilitychange", function () {
			if (!document.hidden && A.stateAt && (Date.now() - A.stateAt) > 30000) {
				loadState(false);
			}
			if (!document.hidden && jobIsActive(activeJob())) {
				scheduleJob(true);
			}
		});
		window.addEventListener("beforeunload", function (event) {
			if (A.dirty) {
				event.preventDefault();
				event.returnValue = "";
			}
		});
	}

	function enhanceMenu() {
		var tabMenu = byId("tabMenu");
		if (tabMenu) {
			var tabs = tabMenu.querySelectorAll(".tab, .tabClicked");
			for (var i = 0; i < tabs.length; i++) {
				var old = tabs[i];
				if (old.tagName.toLowerCase() === "a") {
					continue;
				}
				var href = old.getAttribute("title");
				if (!href) {
					continue;
				}
				var link = document.createElement("a");
				link.className = old.className;
				link.href = href;
				if (old.className.indexOf("tabClicked") !== -1) {
					link.setAttribute("aria-current", "page");
				}
				var child = old.firstChild;
				if (child) {
					var clone = child.cloneNode(true);
					if (child.style && child.style.height) {
						clone.style.height = child.style.height;
					}
					link.appendChild(clone);
				}
				if (old.parentNode) {
					old.parentNode.replaceChild(link, old);
				}
			}
		}
		var mainMenu = byId("mainMenu");
		if (mainMenu) {
			var items = mainMenu.querySelectorAll(".menu");
			for (var j = 0; j < items.length; j++) {
				var item = items[j];
				if (!item.getAttribute("tabindex")) {
					item.setAttribute("tabindex", "0");
					item.setAttribute("role", "link");
					item.addEventListener("keydown", function (event) {
						if (event.key === "Enter" || event.key === " ") {
							event.preventDefault();
							this.click();
						}
					});
				}
			}
		}
	}

	function supportEnabled() {
		if (typeof addons_support !== "undefined" && !addons_support) {
			return false;
		}
		return true;
	}

	function renderGated() {
		var main = byId("addons-main");
		if (!main) {
			return;
		}
		clear(main);
		var wrap = el("div", "addons-stack");
		append(wrap, emptyState(t("Addons_Not_Available", "Add-ons isn't available on this router."), t("Addons_Not_Available_Text", "This build doesn't support the add-on software center, or it is turned off."), [
			linkButton(t("Addons_Back_To_Router", "Back to the router"), "index.asp", { className: "is-primary" })
		]));
		append(main, wrap);
	}

	/* --------------------------------------------------------------------- */
	/* Boot                                                                  */
	/* --------------------------------------------------------------------- */

	function boot() {
		if (A.booted) {
			return;
		}
		var main = byId("addons-main");
		if (!main) {
			return;
		}
		A.booted = true;
		A.page = main.getAttribute("data-addons-page") || "discover";
		A.pageHook = PAGE_HOOKS[A.page] || "";
		var applyBodyClasses = function () {
			var classes = document.body.className.split(/\s+/);
			if (classes.indexOf("addons-page") === -1) {
				document.body.className += " addons-page";
			}
			if (typeof rog_support !== "undefined" && rog_support && classes.indexOf("addons-theme-rog") === -1) {
				document.body.className += " addons-theme-rog";
			}
		};
		applyBodyClasses();
		A.route = parseRoute();
		A.directLoad = !(history.state && history.state.addons);
		try {
			/* A cached menu from an older session may not contain menu_Addons. */
			if (window.Session && typeof ui_lang !== "undefined") {
				Session.set("menuList." + ui_lang, null);
				Session.set("menuExclude", null);
			}
		} catch (e) {
			/* ignore */
		}
		if (typeof show_menu === "function") {
			try {
				show_menu();
			} catch (e) {
				/* the shell still works without the menu */
			}
		}
		/*
		 * show_menu() normally initializes the footer, but a banner helper in
		 * an older shell can fail before it reaches show_footer(). Initialize
		 * the standard footer explicitly so #footer is never left empty.
		 */
		var footer = byId("footer");
		if (footer && !footer.firstChild && typeof show_footer === "function") {
			try {
				show_footer();
			} catch (e) {
				/* footer is non-critical */
			}
		}
		applyBodyClasses();
		enhanceMenu();
		setTimeout(enhanceMenu, 50);
		setTimeout(enhanceMenu, 500);
		if (window.MutationObserver) {
			try {
				var observer = new MutationObserver(function () { enhanceMenu(); });
				var menu = byId("mainMenu");
				var tabs = byId("tabMenu");
				if (menu) {
					observer.observe(menu, { childList: true, subtree: false });
				}
				if (tabs) {
					observer.observe(tabs, { childList: true, subtree: false });
				}
			} catch (e) {
				/* ignore */
			}
		}
		wireWindow();
		if (!supportEnabled()) {
			renderGated();
			return;
		}
		render(true);
		loadState(true);
		loadPage(true);
	}

	if (document.readyState === "loading") {
		document.addEventListener("DOMContentLoaded", boot);
	} else {
		boot();
	}
})();
