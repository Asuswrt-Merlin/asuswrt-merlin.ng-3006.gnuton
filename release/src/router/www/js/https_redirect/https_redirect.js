var cookie = {
	set: function(key, value, days) {
		document.cookie = key + '=' + value + '; expires=' +
			(new Date(new Date().getTime() + ((days ? days : 14) * 86400000))).toUTCString() + '; path=/';
	},
	get: function(key) {
		var r = ('; ' + document.cookie + ';').match(key + '=(.*?);');
		return r ? r[1] : null;
	},
	unset: function(key) {
		document.cookie = key + '=; expires=' +
			(new Date(1)).toUTCString() + '; path=/';
	}
};
/* Main_Login.asp does not load state.js, so the pre-auth theme gate lives in
 * this login-page script. The server processes do_ej tags here too. */
(function(){
	if(window.location.pathname.indexOf("Main_Login.asp") === -1)
		return;
	function isSupport(_ptn){
		var ui_support = [<% get_ui_support(); %>][0];
		return (ui_support[_ptn]) ? ui_support[_ptn] : 0;
	}
/* WEBUI_THEME_LOGIN_START
 * nvram_match() emits only 1 or "", and String() keeps the empty expansion
 * valid JS. All four values are read separately. "modern" and "modern-light"
 * are retired selectable values that resolve to wrt6-dark and wrt6 so existing
 * installs keep their light/dark choice; both wrt6 values add the skin
 * stylesheet after the shared login layer.
 * The territory check mirrors in_territory_code("GD"), a substring test, so
 * GD/01 is caught. territory_code is a double-quoted literal: ej_nvram_get
 * encodes " & < > for browser requests (and doubles backslashes only for app
 * user agents). A stray trailing backslash can break the literal, but then the
 * gate never runs and the page stays legacy. Any error while probing the parent
 * frame fails closed to legacy. */
(function(){
	var requestedModern = String(<% nvram_match("webui_theme_mode","modern","1"); %>) === "1";
	var requestedModernLight = String(<% nvram_match("webui_theme_mode","modern-light","1"); %>) === "1";
	var requestedWrt6 = String(<% nvram_match("webui_theme_mode","wrt6","1"); %>) === "1";
	var requestedWrt6Dark = String(<% nvram_match("webui_theme_mode","wrt6-dark","1"); %>) === "1";
	var requestedDark = requestedWrt6Dark || requestedModern;
	var requestedLight = requestedWrt6 || requestedModernLight;
	var coBrand = String(<% nvram_match("CoBrand","1","1"); %>) === "1" ||
		String(<% nvram_match("CoBrand","2","1"); %>) === "1" ||
		String(<% nvram_match("CoBrand","3","1"); %>) === "1";
	var gundam = "<% nvram_get("territory_code"); %>".search("GD") != -1;
	var supported = !isSupport("rog") && !isSupport("tuf") && !isSupport("TS_UI") &&
		!isSupport("UI4") && !isSupport("business") && !isSupport("proart") &&
		!coBrand && !gundam;
	try {
		if(parent.webWrapper)
			supported = false;
	} catch(e) {
		supported = false;
	}
	if((requestedDark || requestedLight) && supported){
		var variant = requestedDark ? "dark" : "light";
		document.documentElement.setAttribute("data-webui-theme", "modern");
		document.documentElement.setAttribute("data-webui-variant", variant);
		document.write('<link rel="stylesheet" type="text/css" href="/css/webui-modern/webui-modern-login.css">');
		if(variant === "light"){
			document.write('<link rel="stylesheet" type="text/css" href="/css/webui-modern/webui-modern-login-light.css">');
		}
		document.documentElement.setAttribute("data-webui-skin", "wrt6");
		if(requestedLight){
			document.write('<link rel="stylesheet" type="text/css" href="/css/webui-modern/webui-modern-login-wrt6.css">');
		}
		if(requestedDark){
			document.write('<link rel="stylesheet" type="text/css" href="/css/webui-modern/webui-modern-login-wrt6-dark.css">');
		}
	}
	else{
		var markLegacy = function(){
			if(document.body && document.body.className.indexOf("wrapper") === -1)
				return;
			document.documentElement.setAttribute("data-webui-theme", "legacy");
		};
		if(document.body || typeof document.addEventListener !== "function")
			markLegacy();
		else
			document.addEventListener("DOMContentLoaded", markLegacy);
	}
})();
/* WEBUI_THEME_LOGIN_END */
})();
function Check_Https_Redirect_Status(){
	var result = false;

	const isTargetRegionSku = (function(){
		const ttc = '<% nvram_get("territory_code"); %>' || '';
		const targetRegions = ['SG', 'AA', 'EU'];
		return targetRegions.some(region => ttc.startsWith(region));
	})();

	var http_enable = '<% nvram_get("http_enable"); %>';
	if(isTargetRegionSku && isSupport("secure_default") && (http_enable == "2") &&
		(location.protocol != 'https:') &&
		((cookie.get("not_show_https_redirect") != "1") && (cookie.get("from_https_redirect") != "1")) ){
		 result = true;
	}
	cookie.unset("from_https_redirect");
	return result;
}
function Initial_Https_Redirect(){
	$('link[href*="/js/https_redirect/https_redirect.css"]').remove();
	$('link').last().after('<link rel="stylesheet" type="text/css" href="/js/https_redirect/https_redirect.css">');

	$("#https_redirect_component").remove();
	$("body").append(Get_Component_Https_Redirect());
}
function Get_Component_Https_Redirect(){
	var $https_redirect_component = $("<div>").addClass("https_redirect_component").attr("id","https_redirect_component");
	var $content_bg = $("<div>").addClass("content_bg").appendTo($https_redirect_component);
	var $content_container = $("<div>").addClass("content_container").appendTo($content_bg);
	var $main_block = $("<div>").addClass("main_block").appendTo($content_container);
	var $left_block = $("<div>").addClass("left_block").appendTo($main_block);
	$("<div>").addClass("illustration").appendTo($left_block);
	var $right_block = $("<div>").addClass("right_block").appendTo($main_block);
	var $content_container = $("<div>").appendTo($right_block);
	var $logo_block = $("<div>").addClass("logo_block").appendTo($content_container);
	$("<div>").addClass("logo_icon").appendTo($logo_block);
	$("<div>").addClass("logo_desc").appendTo($logo_block).html("Welcome to ASUS Router");

	var $desc_block = $("<div>").addClass("desc_block").appendTo($content_container);
	$desc_block.html(`<#HTTPS_Redirect_Desc#><#HTTPS_Redirect_Desc2#>`);

	var $https_desc_link = $("<div>").addClass("https_desc_link").appendTo($content_container);
	$("<span>").html("<#Click_to_Continue#>").appendTo($https_desc_link);
	$https_desc_link.unbind("click").click(function(e){
		e = e || event;
		e.stopPropagation();
		$("body").append(Get_Component_Https_Desc());
		$("body").find("#https_redirect_component").addClass("blur_effect");
	});

	var $qr_code_and_icon_block = $("<div>").addClass("qr_code_and_icon_block").appendTo($content_container);
	var $scan_qr_code_block = $("<div>").addClass("scan_qr_code_block").appendTo($qr_code_and_icon_block);
	var $qr_code_icon = $("<div>").addClass("qr_code_icon").appendTo($scan_qr_code_block);
	var $scan_title = $("<div>").addClass("scan_title").appendTo($scan_qr_code_block).html("<#Scan_QR_Code_For_Details#>");
	var $illustration_block = $("<div>").addClass("illustration_block").appendTo($qr_code_and_icon_block);
	var $illustration = $("<div>").addClass("illustration").appendTo($illustration_block);

	var $access_http_link = $("<div>").addClass("access_http_link").appendTo($content_container);
	$access_http_link.html("<#Access_HTTP_Protocol#>");
	$access_http_link.unbind("click").click(function(e){
		e = e || event;
		e.stopPropagation();
		$("body").append(Get_Component_Http_Desc());
		$("body").find("#https_redirect_component").addClass("blur_effect");
	});

	$("<div>").addClass("mobile_bottom_space").appendTo($content_container);
	return $https_redirect_component;
}
function Get_Component_Http_Desc(){
	if($("#http_desc_component").length > 0)
		return;
	var $popup_component = $("<div>").addClass("popup_component http_desc no_highlights").attr("id","http_desc_component");
	var $content_container = $("<div>").addClass("content_container").appendTo($popup_component);
	var $desc_text_bg = $("<div>").addClass("desc_text_bg").appendTo($content_container);
	$("<div>")
		.html("<#HTTP_Protocol_Desc#>")
		.appendTo($desc_text_bg);

	var $action_bg = $("<div>").addClass("action_bg").appendTo($content_container);
	var $cb_text_bg = $("<div>").addClass("cb_text_bg").appendTo($action_bg);
	$("<input>").attr({"type":"checkbox", "id":"https_redirect_hint"}).appendTo($cb_text_bg);
	$("<label>").attr("for","https_redirect_hint").html("<#Do_Not_Show_Message_Again#>").appendTo($cb_text_bg);
	var $btn_bg = $("<div>").addClass("btn_bg").appendTo($action_bg);
	var $btn_no = $("<div>").html("<#checkbox_No#>").appendTo($btn_bg);
	$btn_no.unbind("click").click(function(e){
		e = e || event;
		e.stopPropagation();
		$("body").find("#https_redirect_component").removeClass("blur_effect");
		$("body").find("#http_desc_component").remove();
	});
	var $btn_yes = $("<div>").html("<#checkbox_Yes#>").appendTo($btn_bg);
	$btn_yes.unbind("click").click(function(e){
		e = e || event;
		e.stopPropagation();
		if($(this).closest(".popup_component").find("#https_redirect_hint").prop("checked"))
			cookie.set("not_show_https_redirect", "1", 365);

		// cookie.set("from_https_redirect", "1", 1);
		location.reload();
	});
	return $popup_component;
}
function Get_Component_Https_Desc(){
	if($("#popup_component").length > 0)
		return;
	var $popup_component = $("<div>").addClass("popup_component no_highlights").attr("id","popup_https_desc");
	var $content_container = $("<div>").addClass("content_container").appendTo($popup_component);
	var $illustration_bg = $("<div>").addClass("illustration_bg").appendTo($content_container);
	var $desc_text_bg = $("<div>").addClass("desc_text_bg").appendTo($content_container);
	$("<div>")
		.html("<#HTTPS_Protocol_Desc1_AAsku#>")
		.appendTo($desc_text_bg);
	/*
	$("<div>")
		.html("<#HTTPS_Protocol_Desc1#>")
		.appendTo($desc_text_bg);
	$("<div>")
		.html("<#HTTPS_Protocol_Desc2#>")
		.appendTo($desc_text_bg);
	*/
	var $action_bg = $("<div>").addClass("action_bg").appendTo($content_container);
	var $cb_text_bg = $("<div>").addClass("cb_text_bg").appendTo($action_bg);
	$("<input>").attr({"type":"checkbox", "id":"https_redirect_hint"}).appendTo($cb_text_bg);
	$("<label>").attr("for","https_redirect_hint").html("<#Do_Not_Show_Message_Again#>").appendTo($cb_text_bg);
	var $btn_bg = $("<div>").addClass("btn_bg").appendTo($action_bg);
	var $btn_no = $("<div>").html("<#checkbox_No#>").appendTo($btn_bg);
	$btn_no.unbind("click").click(function(e){
		e = e || event;
		e.stopPropagation();
		$("body").find("#https_redirect_component").removeClass("blur_effect");
		$("body").find("#popup_https_desc").remove();
	});
	var $btn_yes = $("<div>").html("<#checkbox_Yes#>").appendTo($btn_bg);
	$btn_yes.unbind("click").click(function(e){
		e = e || event;
		e.stopPropagation();
		if($(this).closest(".popup_component").find("#https_redirect_hint").prop("checked"))
			cookie.set("not_show_https_redirect", "1", 365);

		$("body").find(".popup_component").remove();
		$("body").find("#https_redirect_component").remove();

		// cookie.set("from_https_redirect", "1", 1);
		if(location.protocol != 'https:'){
			const https_lanport = '<% nvram_get("https_lanport"); %>';
			const https_lanip = '<% nvram_get("lan_ipaddr"); %>';
			let redirect_page = window.location.pathname;
			if(redirect_page.indexOf("Main_Login.asp"))
				redirect_page = "/";
			const isAMeshRE = ('<% nvram_get("re_mode"); %>' === '1');
			if (isAMeshRE) {
				const parseLoginInfo = (typeof tryParseJSON === "function") ? tryParseJSON : function(jsonString) {
					try {
						const o = JSON.parse(jsonString);

						if (o && typeof o === "object") {
							return o;
						}
					}
					catch (e) {
						// do something
					}

					return false;
				};

				const loginInfo = parseLoginInfo('<% login_error_info(); %>');
				if (loginInfo && loginInfo.page) {
					redirect_page = loginInfo.page.indexOf('/') === 0 ? loginInfo.page : '/' + loginInfo.page;
				}
			}
			const redirectUrl = `https://${https_lanip}:${https_lanport}${redirect_page}`;
			window.location.href = redirectUrl;
		}
		else
			location.reload();
	});
	return $popup_component;
}
$(document).ready(function(){
/*
	if($(location).attr("pathname").indexOf("Main_Login.asp") > -1){
		var referrer = document.referrer;
		if(referrer.indexOf("login.cgi") > -1){
			return;
		}
	}
	if($(location).attr("pathname").indexOf("QIS_wizard.htm") > -1)
		return;
*/
	if(Check_Https_Redirect_Status())
		Initial_Https_Redirect();
});
