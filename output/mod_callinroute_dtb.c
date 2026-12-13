/*
* FreeSWITCH Modular Media Switching Software Library / Soft-Switch Application
* Copyright (C) 2005-2016, Anthony Minessale II <anthm@freeswitch.org>
*
* Version: MPL 1.1
*
* The contents of this file are subject to the Mozilla Public License Version
* 1.1 (the "License"); you may not use this file except in compliance with
* the License. You may obtain a copy of the License at
* http://www.mozilla.org/MPL/
*
* Software distributed under the License is distributed on an "AS IS" basis,
* WITHOUT WARRANTY OF ANY KIND, either express or implied. See the License
* for the specific language governing rights and limitations under the
* License.
*
* The Original Code is FreeSWITCH Modular Media Switching Software Library / Soft-Switch Application
*
* The Initial Developer of the Original Code is
* Anthony Minessale II <anthm@freeswitch.org>
* Portions created by the Initial Developer are Copyright (C)
* the Initial Developer. All Rights Reserved.
*
* Contributor(s):
*
* Emmanuel Schmidbauer <zhoufeng@xunnew.com>
* lance <675842709@qq.com>
* mod_callinroute_dtb.c -- Call_in_route Module
*
*/
#include "cus_hiredis.h"
#include <dirent.h>
#include <ctype.h>
#include<stdio.h>
#include <stdlib.h>

/* Prototypes */
SWITCH_MODULE_SHUTDOWN_FUNCTION(mod_callinroute_dtb_shutdown);
SWITCH_MODULE_RUNTIME_FUNCTION(mod_callinroute_dtb_runtime);
SWITCH_MODULE_LOAD_FUNCTION(mod_callinroute_dtb_load);

SWITCH_MODULE_DEFINITION(mod_callinroute_dtb, mod_callinroute_dtb_load, mod_callinroute_dtb_shutdown, NULL);

#define OBCALL_EVENT "obcall::info"
#define didisunavliable "vc_didisunavliable"
#define full_callin "vc_full_callin"
#define full_callout "vc_full_callout"
#define unlawful_callin "vc_unlawful_callin"
#define unlawful_callout "vc_unlawful_callout"
#define nocolevel "vc_nocolevel"
#define nolongcalllevel "vc_nolongcalllevel"
#define nointernationcalllevel "vc_nointernationcalllevel"
#define GLOBAL_DTMFMODE "global_dtmfmode"
static const char* global_cf = "callinroute_dtb.conf";
static char global_sn[100] = { '\0' };
switch_bool_t enchans = SWITCH_TRUE;
static void cr_bridge_process(switch_core_session_t* session, char* callnum, switch_bool_t outside, char* flowdata, char* callerid);

struct cr_route {
	char* callinrouteid;
	char* timeid;
	int excutime;
	int proirety;
	int createmode;
	char* routerline;
	char* routername;
	char* optextra;
	char* match_callergroup;
	char* match_callerid;
	int match_callerlen;
	char* match_callednum;
	int match_calledlen;
	char* replace_callerid;
	char* replace_calledtrim;
	char* replace_calledappend;
	int extracalledlen;
	int ifread_extracalled;
	char* readvoice;
	char* moh;
	char* process_mode;
	char* process_defined;
	char* callbackurl;
	char* company_code;

	switch_memory_pool_t* pool;
};
typedef struct cr_route cr_route_t;

static struct {
	char* app_odbc_dsn;
	char* cpn_db_prefix;
	const char* sofia_dsn;
	const char* ob_sip_port;
	int32_t threads;
	int32_t running;
	int32_t syscallcount;
	switch_size_t max_redis_op;
	switch_mutex_t* mutex;
	switch_memory_pool_t* pool;
} globals;

struct cr_time_cdt {
	char* date_time;
	char* mday;
	char* wday;
	char* time_of_day;
	char* tz_offset;
	char* dst;
};
typedef struct cr_time_cdt cr_time_cdt_t;

static int sr_cus_datetime_check(cr_time_cdt_t* crtime, int* offset, const char* tzname)
{
	const char* xdt = zstr(crtime->date_time) ? NULL : crtime->date_time;
	const char* xmday = zstr(crtime->mday) ? NULL : crtime->mday;
	const char* xwday = zstr(crtime->wday) ? NULL : crtime->wday;
	const char* xtod = zstr(crtime->time_of_day) ? NULL : crtime->time_of_day;
	const char* tzoff = crtime->tz_offset;
	const char* isdst = crtime->dst;

	int loffset = -1000;
	int eoffset = -1000;
	int dst = -1000;
	switch_time_t ts = switch_micro_time_now();
	int time_match = -1;
	switch_time_exp_t tm, tm2;

	if (!zstr(isdst)) {
		dst = switch_true(isdst);
	}

	if (!zstr(tzoff) && switch_is_number(tzoff)) {
		loffset = atoi(tzoff);
	}

	switch_time_exp_lt(&tm2, ts);

	if (offset) {
		eoffset = *offset;
		switch_time_exp_tz(&tm, ts, *offset * 3600);
	}
	else if (!zstr(tzname)) {
		switch_time_exp_tz_name(tzname, &tm, ts);
	}
	else {
		tm = tm2;
	}

	if (eoffset == -1000) {
		eoffset = tm.tm_gmtoff / 3600;
	}

	if (loffset == -1000) {
		loffset = eoffset;
	}


	if (time_match && tzoff) {
		time_match = loffset == eoffset;
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG9,
			"CR DateTime Check: TZOFFSET[%d] == %d (%s)\n", eoffset, loffset, time_match ? "PASS" : "FAIL");

	}

	if (time_match && dst > -1) {
		time_match = (tm2.tm_isdst > 0 && dst > 0);
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG9,
			"CR DateTime Check: DST[%s] == %s (%s)\n",
			tm2.tm_isdst > 0 ? "true" : "false", dst > 0 ? "true" : "false", time_match ? "PASS" : "FAIL");

	}

	if (time_match && xdt) {
		char tmpdate[80];
		switch_size_t retsize;
		switch_strftime(tmpdate, &retsize, sizeof(tmpdate), "%Y-%m-%d %H:%M:%S", &tm);
		time_match = switch_fulldate_cmp(xdt, &ts);
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG9,
			"CR DateTime Check: date time[%s] =~ %s (%s)\n", tmpdate, xdt, time_match ? "PASS" : "FAIL");
		if (time_match == 0)
			return 0;
	}

	if (xmday) {
		int test = tm.tm_mday;
		time_match = switch_number_cmp(xmday, test);
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG9,
			"CR DateTime Check: day of month[%d] =~ %s (%s)\n", test, xmday, time_match ? "PASS" : "FAIL");
		if (time_match == 0)
			return 0;
	}

	if (xwday) {
		int test = tm.tm_wday;
		time_match = switch_dow_cmp(xwday, test + 1);
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG9,
			"CR DateTime Check: day of week[%s] =~ %s (%s)\n", switch_dow_int2str(test), xwday, time_match ? "PASS" : "FAIL");
		if (time_match == 0)
			return 0;
	}

	if (xtod) {
		int test = (tm.tm_hour * 60 * 60) + (tm.tm_min * 60) + tm.tm_sec;
		char tmpdate[10];
		switch_snprintf(tmpdate, 10, "%d:%d:%d", tm.tm_hour, tm.tm_min, tm.tm_sec);
		time_match = switch_tod_cmp(xtod, test);
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG9,
			"CR DateTime Check: time of day[%s] =~ %s (%s)\n", tmpdate, xtod, time_match ? "PASS" : "FAIL");
	}

	return time_match;
}

#define cus_datetime_check(crtime) sr_cus_datetime_check(crtime, NULL, NULL)

#define check_tz()														\
	do {																\
		tzoff = switch_channel_get_variable(channel, "tod_tz_offset");		\
		tzname_ = switch_channel_get_variable(channel, "timezone");			\
		if (!zstr(tzoff) && switch_is_number(tzoff)) {					\
			offset = atoi(tzoff);										\
			break;														\
		} else {														\
			tzoff = NULL;												\
		}																\
	} while(tzoff)

struct cr_caller {
	char* username;
	int caller_type;
};
typedef struct cr_caller cr_caller_t;

static switch_status_t load_config(void)
{
	switch_status_t status = SWITCH_STATUS_SUCCESS;
	switch_xml_t cfg, xml, settings, param;

	if (!(xml = switch_xml_open_cfg(global_cf, &cfg, NULL))) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "Open of %s failed\n", global_cf);
		status = SWITCH_STATUS_TERM;
		goto errend;
	}

	switch_mutex_lock(globals.mutex);
	if ((settings = switch_xml_child(cfg, "settings"))) {
		for (param = switch_xml_child(settings, "param"); param; param = param->next) {
			char* var = (char*)switch_xml_attr_soft(param, "name");
			char* val = (char*)switch_xml_attr_soft(param, "value");

			if (!strcasecmp(var, "app_odbc_dsn")) {
				switch_safe_free(globals.app_odbc_dsn);
				globals.app_odbc_dsn = strdup(val ? val : "");
			}
			else if (!strcasecmp(var, "cpn_db_prefix")) {
				switch_safe_free(globals.cpn_db_prefix);
				globals.cpn_db_prefix = strdup(val ? val : "tvsco8000_");
			}
			else if (!strcasecmp(var, "max_redis_op"))
			{
				globals.max_redis_op = switch_safe_atoi(val, 0);
			}
		}
	}

	if (globals.max_redis_op > 0 && globals.max_redis_op < 100)
		globals.max_redis_op = 100;

	switch_mutex_unlock(globals.mutex);
errend:
	if (xml) {
		switch_xml_free(xml);
	}

	return status;
}

static char* cus_execute_sql2str(char* sql, char* resbuf, size_t len)
{
	char* ret = NULL;

	switch_cache_db_handle_t* dbh = NULL;

	if (!globals.sofia_dsn) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "Error Opening DB\n");
		goto end;
	}
	else
	{
		if (switch_cache_db_get_db_handle_dsn(&dbh, globals.sofia_dsn) != SWITCH_STATUS_SUCCESS) {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "Error Opening DB\n");
			goto end;
		}
	}

	ret = switch_cache_db_execute_sql2str(dbh, sql, resbuf, len, NULL);

end:
	switch_cache_db_release_db_handle(&dbh);

	return ret;
}

static char* cr_execute_app_sql2str(char* sql, char* resbuf, size_t len)
{
	char* ret = NULL;
	switch_cache_db_handle_t* dbh = NULL;

	if (zstr(globals.app_odbc_dsn)) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "app_odbc_dsn is not configured\n");
		goto end;
	}

	if (switch_cache_db_get_db_handle_dsn(&dbh, globals.app_odbc_dsn) != SWITCH_STATUS_SUCCESS) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "Error opening app_odbc_dsn\n");
		goto end;
	}

	ret = switch_cache_db_execute_sql2str(dbh, sql, resbuf, len, NULL);

end:
	switch_cache_db_release_db_handle(&dbh);
	return ret;
}

static switch_bool_t cr_is_mobile_number(const char* number)
{
	switch_size_t i;

	if (zstr(number) || strlen(number) != 11 || number[0] != '1' || number[1] < '3' || number[1] > '9') {
		return SWITCH_FALSE;
	}

	for (i = 0; i < 11; i++) {
		if (!isdigit((unsigned char)number[i])) {
			return SWITCH_FALSE;
		}
	}

	return SWITCH_TRUE;
}

/*
 * 外呼手机号码归属地处理：
 * 11 位手机号码通过企业归属地表判断；匹配记录为非本地时在号码前补 0。
 * 数据库查询异常时保持原号码，避免因归属地服务异常阻断呼叫。
 */
static const char* cr_normalize_mobile_destination(switch_core_session_t* session, const char* destination, const char* company_code)
{
	char chanid[64] = "";
	char is_nonlocal[8] = "";
	char locationid[8] = "";
	char database[128] = "";
	char* sql = NULL;
	const char* prefix;
	switch_size_t i;

	if (!cr_is_mobile_number(destination) || zstr(company_code)) {
		return destination;
	}

	sql = switch_mprintf("SELECT `chanid` FROM `tx_companys` WHERE `company_code` = '%q' LIMIT 1", company_code);
	if (!cr_execute_app_sql2str(sql, chanid, sizeof(chanid)) || zstr(chanid)) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
			"Unable to get company database for mobile destination [%s], keep original number\n", destination);
		switch_safe_free(sql);
		return destination;
	}
	switch_safe_free(sql);

	for (i = 0; chanid[i] != '\0'; i++) {
		if (!isalnum((unsigned char)chanid[i]) && chanid[i] != '_') {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_ERROR,
				"Invalid company database chanid [%s]\n", chanid);
			return destination;
		}
	}

	prefix = zstr(globals.cpn_db_prefix) ? "tvsco8000_" : globals.cpn_db_prefix;
	switch_snprintf(database, sizeof(database), "%s%s", prefix, chanid);
	for (i = 0; database[i] != '\0'; i++) {
		if (!isalnum((unsigned char)database[i]) && database[i] != '_') {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_ERROR,
				"Invalid company database name [%s]\n", database);
			return destination;
		}
	}

	memcpy(locationid, destination, 7);
	locationid[7] = '\0';
	sql = switch_mprintf(
		"SELECT CASE WHEN COUNT(*) >= 1 AND MIN(`is_local`) = 0 THEN 1 ELSE 0 END "
		"FROM `%s`.`tx_company_contact_geo_location` "
		"WHERE `company_code` = '%q' AND `locationid` = '%q'",
		database, company_code, locationid);

	if (!cr_execute_app_sql2str(sql, is_nonlocal, sizeof(is_nonlocal))) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
			"Unable to query geo location [%s] for mobile destination [%s], keep original number\n",
			locationid, destination);
	}
	else if (switch_safe_atoi(is_nonlocal, 0) == 1) {
		const char* normalized = switch_core_session_sprintf(session, "0%s", destination);
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_INFO,
			"Non-local mobile destination [%s] normalized to [%s]\n", destination, normalized);
		switch_safe_free(sql);
		return normalized;
	}

	switch_safe_free(sql);
	return destination;
}

static char* cr_get_contact(const char* caller_id_number, switch_bool_t* is_ob)
{
	char* contact, * sql;
	char res[20] = "";
	contact = sql = NULL;

	sql = switch_mprintf("select `orig_server_host` from `sip_registrations` where `sip_user` = '%s'", caller_id_number);
	cus_execute_sql2str(sql, res, 20);

	if (!zstr(res)) {
		char* local_ip = switch_core_get_variable_dup("local_ip_v4");
		if (local_ip)
		{
			if (!strcmp(local_ip, res))
				contact = switch_mprintf("user/%s", caller_id_number);
			else
			{
				char* external_rtp_ip = switch_core_get_variable("external_rtp_ip");
				if (zstr(external_rtp_ip))
					contact = switch_mprintf("sofia/outbound/%s@%s:%s", caller_id_number, res, globals.ob_sip_port);
				else
					contact = switch_mprintf("[sip_h_X-CUS-EXT-IP=%s]sofia/outbound/%s@%s:%s", external_rtp_ip, caller_id_number, res, globals.ob_sip_port);
				*is_ob = SWITCH_TRUE;
			}
		}
		switch_safe_free(local_ip);
	}
	else
		contact = switch_mprintf("user/%s", caller_id_number);

	switch_safe_free(sql);
	return contact;
}

static void cr_get_caller(cr_caller_t* caller, const char* channel_name)
{
	char* p;
	if (!strncmp(channel_name, "sofia/external", 14))
	{
		p = strchr(channel_name + 14, '/');
		if (p)
		{
			caller->username = p + 1;
			caller->caller_type = 1;
		}
	}
	else if (!strncmp(channel_name, "sofia/internal/", 15))
	{
		caller->username = (char*)channel_name + 15;
		caller->caller_type = 0;
	}
	if (caller->username && (p = strchr(caller->username, '@')))
	{
		*p++ = '\0';
	}
}

// 添加正则匹配函数
static switch_bool_t regex_match(const char* pattern, const char* str) {
	switch_regex_t* regex = NULL;
	int ovector[30];
	int match_count;

	if (zstr(pattern) || zstr(str)) {
		return SWITCH_FALSE;
	}

	match_count = switch_regex_perform(str, pattern, &regex, ovector,
		sizeof(ovector) / sizeof(ovector[0]));
	switch_regex_safe_free(regex);

	return match_count > 0 ? SWITCH_TRUE : SWITCH_FALSE;
}

static char* cr_get_trunk(char* dst, char** rpdst, const char* company_code) 
{
    char* raw_dst = dst;
    char* trunkid = NULL;
    char* cmd = NULL;
    hiredis_resp_t resps = { 0 };
    char** cmds = NULL;
    hiredis_resp_t** respss = NULL;
    switch_size_t loop_c;
    int best_level = -1;
    char* best_trunkid = NULL;
    char* best_rprefix = NULL;

    if (!dst || !rpdst || !company_code) {
        return NULL;
    }

    *rpdst = NULL;

    cmd = switch_mprintf("default hkeys cor_route_%s", company_code);
    raw_api(cmd, NULL, NULL, &resps);
    switch_safe_free(cmd);

    if (!resps.resp) {
        goto end;
    }

    loop_c = resps.count;
    if (globals.max_redis_op && loop_c > globals.max_redis_op) {
        loop_c = globals.max_redis_op;
    }

    switch_zmalloc(cmds, loop_c * sizeof(char*));
    switch_zmalloc(respss, loop_c * sizeof(hiredis_resp_t*));
    
    if (!cmds || !respss) {
        goto cleanup;
    }

    for (switch_size_t i = 0; i < loop_c; i++) {
        switch_zmalloc(respss[i], sizeof(hiredis_resp_t));
        if (!respss[i]) {
            continue;
        }
        
        if (resps.resp[i]) {
            cmds[i] = switch_mprintf("hmget callout_%q trunkid prefix rprefix level", resps.resp[i]);
        }
    }

    raw_pipe_api("default", cmds, NULL, respss, loop_c);

    for (switch_size_t i = 0; i < loop_c; i++) {
        hiredis_resp_t* resps_1 = respss[i];
        if (!resps_1 || !resps_1->resp || resps_1->count != 4) {
            switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG, "Skip invalid response at index %zu\n", i);
            continue;
        }

        switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, 
            "Processing response %zu: trunkid=%s, prefix=%s, rprefix=%s, level=%s\n",
            i, resps_1->resp[0], resps_1->resp[1], resps_1->resp[2], resps_1->resp[3]);

        if (!zstr(resps_1->resp[0]) && !zstr(resps_1->resp[1])) {

            if (regex_match(resps_1->resp[1], raw_dst)) {
                int route_level = switch_safe_atoi(resps_1->resp[3], 0);

                if (route_level > best_level) {
                    switch_safe_free(best_trunkid);
                    switch_safe_free(best_rprefix);
                    best_trunkid = switch_mprintf("%s", resps_1->resp[0]);
                    best_rprefix = zstr(resps_1->resp[2]) ? NULL : switch_mprintf("%s", resps_1->resp[2]);
                    best_level = route_level;
                }
            }
        }
    }

    if (best_trunkid) {
        trunkid = best_trunkid;
        if (best_rprefix) {
            *rpdst = switch_mprintf("%s%s", best_rprefix, raw_dst);
        } else {
            *rpdst = switch_mprintf("%s", raw_dst);
        }
        switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO,
            "Found matching route: trunkid=%s, level=%d, prefix matched, rprefix=%s, rpdst=%s\n",
            trunkid, best_level, best_rprefix ? best_rprefix : "", *rpdst);
        switch_safe_free(best_rprefix);
    }

cleanup:
    if (resps.resp) {
        free_resps(&resps);
    }
    
    if (cmds && respss) {
        for (switch_size_t i = 0; i < loop_c; i++) {
            if (respss[i]) {
                free_resps(respss[i]);
                switch_safe_free(respss[i]);
            }
            switch_safe_free(cmds[i]);
        }
    }
    
    switch_safe_free(cmds);
    switch_safe_free(respss);

end:
    return trunkid;
}

static void cr_get_trunk_by_id(const char* trunkid, char* dst, char** rpdst, const char* company_code)
{
	char* raw_dst = dst;
	hiredis_resp_t resps = { 0 };
	char* cmd = NULL;
	cmd = switch_mprintf("default hmget trunk_%s_%s prefix rprefix", company_code, trunkid);
	raw_api(cmd, NULL, NULL, &resps);
	switch_safe_free(cmd);
	if (resps.resp && resps.count == 2) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING, "find trunk raw_dst %s prefix %s rprefix %s\n", raw_dst, resps.resp[0], resps.resp[1]);
	}
	if (resps.resp && resps.count == 2 && !zstr(resps.resp[0])  && !strncmp(raw_dst, resps.resp[0], strlen(resps.resp[0])))
	{
		switch_size_t  prefix_len = strlen(resps.resp[0]);
		raw_dst = raw_dst + prefix_len;
		*rpdst = switch_mprintf("%s%s", resps.resp[1], raw_dst);
	    switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING, "find trunk raw_dst %s prefix %s rprefix %s\n", raw_dst,resps.resp[0],resps.resp[1]);
	}
	else
	{
		*rpdst = switch_mprintf("%s", raw_dst);
	}
	free_resps(&resps);
}
//update zf 2020-05-16

static void cr_get_trunk_ipaddr_by_id(const char* trunkid, char* dst, char** rpdst, const char* company_code)
{
	char* raw_dst = dst;
	hiredis_resp_t resps = { 0 };
	char* cmd = NULL;
	cmd = switch_mprintf("default hmget trunk_%s_%s prefix rprefix ipaddr port", company_code, trunkid);
	raw_api(cmd, NULL, NULL, &resps);
	switch_safe_free(cmd);
	if (resps.resp && resps.count == 4 && !zstr(resps.resp[0]) && !zstr(resps.resp[1]) && !strncmp(raw_dst, resps.resp[0], strlen(resps.resp[0])))
	{
		switch_size_t  prefix_len = strlen(resps.resp[0]);
		raw_dst = raw_dst + prefix_len;
		*rpdst = switch_mprintf("sip:%s@%s:%s", raw_dst, resps.resp[2], resps.resp[3]);
	}
	free_resps(&resps);
}
static void cr_get_trunk_ipaddr(char* dst, char** rpdst, const char* company_code)
{
	hiredis_resp_t resps = { 0 };
	char* cmd = NULL;
	char* trunkid = NULL;
	char* rpdst1 = NULL;
	trunkid = cr_get_trunk(dst, &rpdst1, company_code);
	cmd = switch_mprintf("default hmget trunk_%s_%s ipaddr port", company_code, trunkid);
	raw_api(cmd, NULL, NULL, &resps);
	switch_safe_free(cmd);
	if (resps.resp && resps.count == 2 && !zstr(resps.resp[0]) && !zstr(resps.resp[1]))
	{
		*rpdst = switch_mprintf("sip:%s@%s:%s", rpdst1, resps.resp[0], resps.resp[1]);
	}
	switch_safe_free(trunkid);
	switch_safe_free(rpdst1);
	free_resps(&resps);
}
//-------------------------------------end update 2020-0516-----------------------------------------------

static char* cr_get_company_did(const char* company_code)
{
	char* res, * cmd;
	res = cmd = NULL;
	cmd = switch_mprintf("default hget cpn_info_%q company_did", company_code);
	raw_api(cmd, NULL, &res, NULL);
	switch_safe_free(cmd);
	return res;
}

static switch_bool_t check_company_status(const char* company_code)
{
	switch_bool_t pass = SWITCH_TRUE;
	char* res, * cmd;
	res = cmd = NULL;
	cmd = switch_mprintf("default hget cpn_info_%q company_status", company_code);
	raw_api(cmd, NULL, &res, NULL);

	if (!zstr(res))
	{
		int t = atoi(res);
		if (t == 0)
		{
			pass = SWITCH_FALSE;
		}
	}
	else
		pass = SWITCH_FALSE;

	switch_safe_free(cmd);
	switch_safe_free(res);

	return pass;
}

static switch_bool_t check_sys_blacklist(const char* caller, int type, int callertype)
{
	switch_bool_t pass = SWITCH_TRUE;
	//char *p;
	char* res, * cmd;
	res = cmd = NULL;
	cmd = switch_mprintf("default hget sys_blacklist %q", caller);
	raw_api(cmd, NULL, &res, NULL);

	if (!zstr(res))
	{
		int t = atoi(res);
		if (t == type || t == 3)
		{
			pass = SWITCH_FALSE;
		}
	}

	switch_safe_free(cmd);
	switch_safe_free(res);

	return pass;
}

static switch_bool_t check_blacklist(const char* caller, int type, int callertype, const char* company_code)
{
	switch_bool_t pass = SWITCH_TRUE;
	//char *p;
	char* res, * cmd;
	res = cmd = NULL;
	cmd = switch_mprintf("default hget bl_%q %q", company_code, caller);
	raw_api(cmd, NULL, &res, NULL);

	if (!zstr(res))
	{
		int t = atoi(res);
		if (t == type || t == 3)
		{
			pass = SWITCH_FALSE;
		}
	}

	switch_safe_free(cmd);
	switch_safe_free(res);

	return pass;
}

static switch_bool_t cr_check_phonenum_resource(const char* phonenum, const char* company_code)
{
	switch_bool_t pass = SWITCH_TRUE;
	/*char* res = NULL;
	char* cmd = NULL;
	cmd = switch_mprintf("default hget sys_phonenum_resource %s_%s", phonenum, company_code);
	raw_api(cmd, NULL, &res, NULL);
	switch_safe_free(cmd);

	if (!zstr(res))
	{
		if (atoi(res) != 1) pass = SWITCH_FALSE;
	}
	else
		pass = SWITCH_FALSE;

	switch_safe_free(cmd);
	switch_safe_free(res);*/

	return pass;
}
static switch_bool_t cr_check_ivrchans(int call_type, const char* company_code, const char* uuid)
{
	return SWITCH_TRUE;
}
/*
static switch_bool_t cr_check_ivrchans(int call_type, const char *company_code, const char *uuid)
{
	switch_bool_t pass = SWITCH_TRUE;
	hiredis_resp_t resps = { 0 };
	char *cmd = NULL;
	int real_callin_count;
	int real_callout_count;
	int real_syscount=0;
	real_callin_count=0;
	real_callout_count=0;

	cmd = switch_mprintf("ivrchans hmget ivrchans_%q ivrcallincount ivrcalloutcount", company_code);
	raw_api(cmd, NULL, NULL, &resps);
	switch_safe_free(cmd);


	if (resps.resp && resps.count == 2)
	{
		char *res = NULL;
		int callin_limit = switch_safe_atoi(resps.resp[0], 0);
		int callout_limit = switch_safe_atoi(resps.resp[1], 0);

		cmd = switch_mprintf("ivrchans HLEN chans_callin_%q", company_code);
		raw_api(cmd, NULL, &res, NULL);
		switch_safe_free(cmd);
		real_callin_count=switch_safe_atoi(res, 0);

		cmd = switch_mprintf("ivrchans HLEN chans_callout_%q", company_code);
		raw_api(cmd, NULL, &res, NULL);
		switch_safe_free(cmd);
		real_callout_count=switch_safe_atoi(res, 0);

		if (call_type == 0)
		{
			if (real_callin_count >= callin_limit)
			{
				pass = SWITCH_FALSE;
			}
			else
			{
				cmd = switch_mprintf("ivrchans HSET chans_callin_%s %s_%s 1", company_code, global_sn, uuid);
				raw_api(cmd, NULL, NULL, NULL);
			}
		}
		else
		{
			if (real_callout_count >= callout_limit)
			{
				pass = SWITCH_FALSE;
			}
			else
			{
				cmd = switch_mprintf("ivrchans HSET chans_callout_%s %s_%s 1", company_code, global_sn, uuid);
				raw_api(cmd, NULL, NULL, NULL);
			}
		}


		switch_safe_free(res);
	}
	else
		pass = SWITCH_FALSE;

	real_syscount=(real_callin_count+real_callout_count);
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING, "real_syscount is %d,lcx syscallcount is %d  \n", real_syscount,globals.syscallcount);

	if(real_syscount>globals.syscallcount)
	{
		pass = SWITCH_FALSE;
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "real_syscount is %d,lcx syscallcount is %d ,out of lcx syscallcount!\n", real_syscount,globals.syscallcount);
	}
	switch_safe_free(cmd);
	free_resps(&resps);

	return SWITCH_TRUE;
}
*/

static void cr_del_ivrchans(int call_type, const char* company_code, const char* uuid)
{
	char* cmd = NULL;
	cmd = switch_mprintf("ivrchans HDEL chans_%s_%s %s_%s", call_type == 0 ? "callin" : "callout", company_code, global_sn, uuid);
	raw_api(cmd, NULL, NULL, NULL);
	switch_safe_free(cmd);
}

static void cr_check_dtmfmode(const char* did, switch_core_session_t* session, switch_caller_extension_t* extension)
{
	char* res = NULL;
	char* cmd = NULL;

	cmd = switch_mprintf("default hget sys_callin_did %s", did);
	raw_api(cmd, NULL, &res, NULL);

	if (!zstr(res))
	{
		if (!strcmp("inband", res)) {
			switch_caller_extension_add_application(session, extension, "start_dtmf", NULL);
		}
		else if (!strcmp("info", res)) {
			switch_caller_extension_add_application(session, extension, "set", "dtmf_type=info");
		}
	}
	else
	{
		char* dtmf_type = switch_core_get_variable_dup(GLOBAL_DTMFMODE);
		if (!zstr(dtmf_type))
		{
			if (!strcmp("inband", dtmf_type)) {
				switch_caller_extension_add_application(session, extension, "start_dtmf", NULL);
			}
			else if (!strcmp("info", dtmf_type)) {
				switch_caller_extension_add_application(session, extension, "set", "dtmf_type=info");
			}
		}
		switch_safe_free(dtmf_type);
	}

	switch_safe_free(cmd);
	switch_safe_free(res);
}

static switch_bool_t cr_check_iflocalrb(const char* trunkid)
{
	switch_bool_t iflocalrb = SWITCH_FALSE;
	char* res = NULL;
	char* cmd = NULL;

	cmd = switch_mprintf("default hget trunk_%q iflocalrb", trunkid);
	raw_api(cmd, NULL, &res, NULL);

	if (switch_safe_atoi(res, 0) > 0)
	{
		iflocalrb = SWITCH_TRUE;
	}

	switch_safe_free(cmd);
	switch_safe_free(res);
	return iflocalrb;
}

static int cr_check_extcall_auth(switch_channel_t* channel, const char* channel_name, switch_bool_t outside, const char* destination, const char* realdst, const char* company_code)
{
	int pass = 1;
	if (channel_name)
	{
		if (!strncmp(channel_name, "sofia/internal", 14))
		{
			int auth = switch_safe_atoi(switch_channel_get_variable(channel, "cus_calllevel"), 0);
			if (auth)
			{
				if (outside)
				{
					hiredis_resp_t resps = { 0 };
					char* cmd = NULL, * lc_prefix = "1", * ld_prefix = "0", * dd_prefix = "00";
					cmd = switch_mprintf("default hmget ext_calloutlevel_%s  lc_prefix ld_prefix dd_prefix", company_code);
					raw_api(cmd, NULL, NULL, &resps);
					switch_safe_free(cmd);
					if (resps.resp && resps.count == 3)
					{
						lc_prefix = resps.resp[0];
						ld_prefix = resps.resp[1];
						dd_prefix = resps.resp[2];
					}
					//pass = auth;
					//if calllevel is bigger than 0,then local call is permited
					switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "lc_prefix [%s],ld_prefix [%s],dd_prefix [%s],\n", lc_prefix, ld_prefix, dd_prefix);
					if (auth == 1)
					{
						if (dd_prefix && !strncmp(realdst, dd_prefix, strlen(dd_prefix)))
						{
							pass = 3;
						}
						else if (ld_prefix && !strncmp(realdst, ld_prefix, strlen(ld_prefix)))
						{
							pass = 2;
						}
						else if ((lc_prefix && !strncmp(realdst, lc_prefix, strlen(lc_prefix)))||zstr(lc_prefix))
						{
							pass = 0;
						}
					}
					else if (auth == 2) {
						if (dd_prefix && !strncmp(realdst, dd_prefix, strlen(dd_prefix)))
						{
							pass = 3;
						}
						else if (ld_prefix && !strncmp(realdst, ld_prefix, strlen(ld_prefix)))
						{
							pass = 0;
						}
						else if ((lc_prefix && !strncmp(realdst, lc_prefix, strlen(lc_prefix)))||zstr(lc_prefix))
						{
							pass = 0;
						}
					}
					else {
						if (dd_prefix && !strncmp(realdst, dd_prefix, strlen(dd_prefix)))
						{
							pass = 0;
						}
						else if (ld_prefix && !strncmp(realdst, ld_prefix, strlen(ld_prefix)))
						{
							pass = 0;
						}
						else if ((lc_prefix && !strncmp(realdst, lc_prefix, strlen(lc_prefix)))||zstr(lc_prefix))
						{
							pass = 0;
						}
					}
					free_resps(&resps);
				}
				else if (auth >= 1)
				{
					if (!zstr(company_code))
					{
						int len = strlen(company_code);
						if (!strncmp(destination, company_code, len))
						{
							pass = 0;
						}
					}
				}
			}
			else if (!outside && !zstr(company_code))
			{
				int len = strlen(company_code);
				pass = -1;
				if (!strncmp(destination, company_code, len))
				{
					pass = 0;
				}
			}
		}
		else
		{
			pass = 0;
		}
	}
	return pass;
}

static char* cr_getextpara(const char* user, const char* var, switch_core_session_t* session)
{
	char* mydata = NULL, * res = NULL;
	switch_xml_t x_user = NULL, x_param, x_params;
	char* domain = NULL, * dup_domain = NULL;

	if (zstr(user) || zstr(var)) {
		goto done;
	}

	if (!(mydata = strdup(user))) {
		goto done;
	}

	if ((domain = strchr(mydata, '@'))) {
		*domain++ = '\0';
	}
	else {
		domain = switch_core_get_domain(SWITCH_TRUE);
		dup_domain = domain;
	}

	if (!domain) {
		goto done;
	}

	if (switch_xml_locate_user_merged("id", mydata, domain, NULL, &x_user, NULL) != SWITCH_STATUS_SUCCESS) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Can't find user [%s@%s]\n", user, domain);
		goto done;
	}

	if ((x_params = switch_xml_child(x_user, "params"))) {
		for (x_param = switch_xml_child(x_params, "param"); x_param; x_param = x_param->next) {
			const char* pvar = switch_xml_attr_soft(x_param, "name");
			const char* val = switch_xml_attr(x_param, "value");

			if (!strcmp(pvar, var)) {
				if (!zstr(val)) {
					res = switch_mprintf("%s.httpfile", val);
				}
				break;
			}
		}
	}
done:

	if (x_user) {
		switch_xml_free(x_user);
	}

	switch_safe_free(mydata);
	switch_safe_free(dup_domain);

	return res;
}

struct cr_failtransfer {
	char* callee;
	char* use_gateway;
	char* gw_outbound_call_id;
};
typedef struct cr_failtransfer cr_failtransfer_t;

static switch_bool_t cr_check_ext_failtransfer(const char* user, int type, switch_core_session_t* session, cr_failtransfer_t * failtransfer)
{
	switch_bool_t outside = SWITCH_FALSE, if_unconditional_transfer = SWITCH_FALSE;
	char* mydata = NULL, * iftype = NULL, * transfer_dst = NULL;
	switch_xml_t x_user = NULL, x_param, x_params, x_variable, x_variables;
	char* domain = NULL, * dup_domain = NULL;
	char* var_if_unconditional_transfer = "cus_if_unconditional_transfer", * var_iftype = "cus_if_busy_transfer", * var = "cus_busy_transfer";
	int t = 0;

	if (!failtransfer) {
		goto done;
	}

	if (zstr(user)) {
		goto done;
	}

	if (!(mydata = strdup(user))) {
		goto done;
	}

	if ((domain = strchr(mydata, '@'))) {
		*domain++ = '\0';
	}
	else {
		domain = switch_core_get_domain(SWITCH_TRUE);
		dup_domain = domain;
	}
	//switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "user [%s],domain[%s]\n", user, domain);
	if (!domain) {
		goto done;
	}

	switch (type)
	{
	case 2:
		var_iftype = "cus_if_noresponse_transfer";
		var = "cus_noresponse_transfer";
		break;
	case 3:
		var_iftype = "cus_if_offline_transfer";
		var = "cus_offline_transfer";
		break;
	default:
		break;
	}
	//switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "var_iftype [%s],var[%s]\n", var_iftype, var);
	if (switch_xml_locate_user_merged("id", mydata, domain, NULL, &x_user, NULL) != SWITCH_STATUS_SUCCESS) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Can't find user [%s@%s]\n", user, domain);
		goto done;
	}

	if ((x_params = switch_xml_child(x_user, "params"))) {
		for (x_param = switch_xml_child(x_params, "param"); x_param; x_param = x_param->next) {
			const char* pvar = switch_xml_attr_soft(x_param, "name");
			const char* val = switch_xml_attr(x_param, "value");

			if (!strcmp(pvar, var_if_unconditional_transfer)) {
				if (val && strcmp("0", val)) {
					if_unconditional_transfer = SWITCH_TRUE;
					break;
				}
				t++;
				if (t == 3) break;
			}
			else if (!strcmp(pvar, var_iftype)) {
				if (val && strcmp("0", val)) {
					iftype = strdup(val);
				}
				else
					break;
				t++;
				if (t == 3) break;
			}
			else if (!strcmp(pvar, var)) {
				if (!zstr(val)) {
					transfer_dst = strdup(val);
				}
				else
					break;
				t++;
				if (t == 3) break;
			}
		}
	}

	if (!if_unconditional_transfer && iftype && transfer_dst)
	{
		if (!strcmp("2", iftype))
		{
			outside = SWITCH_TRUE;
		}
		failtransfer->callee = transfer_dst;

		if (outside)
		{
			t = 0;
			if ((x_variables = switch_xml_child(x_user, "variables"))) {
				for (x_variable = switch_xml_child(x_variables, "variable"); x_variable; x_variable = x_variable->next) {
					const char* pvar = switch_xml_attr_soft(x_variable, "name");
					const char* val = switch_xml_attr(x_variable, "value");

					if (!strcmp(pvar, "use_gateway")) {
						if (!zstr(val)) {
							failtransfer->use_gateway = strdup(val);
						}
						t++;
						if (t == 2) break;
					}
					else if (!strcmp(pvar, "gw_outbound_call_id")) {
						if (!zstr(val)) {
							failtransfer->gw_outbound_call_id = strdup(val);
						}
						t++;
						if (t == 2) break;
					}
				}
			}
		}
	}

	switch_safe_free(iftype);
	if (transfer_dst && (!failtransfer || transfer_dst != failtransfer->callee)) {
		switch_safe_free(transfer_dst);
	}
done:

	if (x_user) {
		switch_xml_free(x_user);
	}

	switch_safe_free(mydata);
	switch_safe_free(dup_domain);

	return outside;
}

static switch_bool_t cr_check_if_ext(const char* user, const char* company_code)
{
	switch_bool_t if_ext = SWITCH_FALSE;
	char* res = NULL, * cmd = NULL;

	if (zstr(user)) {
		goto done;
	}

	cmd = switch_mprintf("default sismember ext_info_%s %s%s", company_code, company_code, user);
	raw_api(cmd, NULL, &res, NULL);
	if (res && !strcmp("1", res))
	{
		if_ext = SWITCH_TRUE;
	}

	switch_safe_free(res);
	switch_safe_free(cmd);
done:
	return if_ext;
}

static const char* cr_get_display_number(const char* number, const char* company_code)
{
	size_t company_code_len;

	if (zstr(number) || zstr(company_code)) {
		return number;
	}

	company_code_len = strlen(company_code);
	if (strlen(number) > company_code_len && !strncmp(number, company_code, company_code_len)) {
		return number + company_code_len;
	}

	return number;
}

static void cr_export_caller_number(switch_core_session_t* session, switch_caller_extension_t* extension, const char* number)
{
	if (zstr(number)) {
		return;
	}

	switch_caller_extension_add_application(session, extension, "export", switch_core_session_sprintf(session, "origination_caller_id_name=%s", number));
	switch_caller_extension_add_application(session, extension, "export", switch_core_session_sprintf(session, "origination_caller_id_number=%s", number));
	switch_caller_extension_add_application(session, extension, "export", switch_core_session_sprintf(session, "effective_caller_id_name=%s", number));
	switch_caller_extension_add_application(session, extension, "export", switch_core_session_sprintf(session, "effective_caller_id_number=%s", number));
	switch_caller_extension_add_application(session, extension, "export", switch_core_session_sprintf(session, "sip_contact_user=%s", number));
}

static void cr_set_channel_caller_number(switch_core_session_t* session, switch_channel_t* channel, const char* number)
{
	switch_caller_profile_t* caller_profile = NULL;

	if (zstr(number)) {
		return;
	}

	switch_channel_set_variable(channel, "origination_caller_id_name", number);
	switch_channel_set_variable(channel, "origination_caller_id_number", number);
	switch_channel_set_variable(channel, "effective_caller_id_name", number);
	switch_channel_set_variable(channel, "effective_caller_id_number", number);
	switch_channel_set_variable(channel, "caller_id_name", number);
	switch_channel_set_variable(channel, "caller_id_number", number);

	if ((caller_profile = switch_channel_get_caller_profile(channel))) {
		caller_profile->caller_id_name = switch_core_session_strdup(session, number);
		caller_profile->caller_id_number = switch_core_session_strdup(session, number);
	}
}

struct http_file_context {
	int samples;
	switch_file_handle_t fh;
	char* cache_file;
	char* cache_file_base;
	char* meta_file;
	char* metadata;
	time_t expires;
	switch_file_t* lock_fd;
	switch_memory_pool_t* pool;
	int del_on_close;
	char* dest_url;
	char* ua;
	switch_event_t* url_params;

	struct {
		char* ext;
	} read;

	struct {
		char* file_name;
		char* profile_name;
		char* file;
		char* method;
		char* name;
		char uuid_str[SWITCH_UUID_FORMATTED_LENGTH + 1];
	} write;

	switch_mutex_t* mutex;
	switch_thread_rwlock_t* rwlock;
};

typedef struct http_file_context http_file_context_t;

static char* cr_get_ringback(switch_core_session_t* session, const char* httpfile_ringback)
{
	char* ringback = NULL;
	switch_file_handle_t fh = { 0 };
	switch_codec_implementation_t read_impl = { 0 };
	int flags = SWITCH_FILE_FLAG_READ | SWITCH_FILE_DATA_SHORT;

	if (switch_channel_pre_answer(switch_core_session_get_channel(session)) != SWITCH_STATUS_SUCCESS) {
		return NULL;
	}

	fh.prefix = SWITCH_GLOBAL_dirs.base_dir;
	switch_core_session_get_read_impl(session, &read_impl);
	
	if (switch_core_file_open(&fh,
		switch_core_session_sprintf(session, "%s%s%s", fh.prefix, SWITCH_PATH_SEPARATOR, httpfile_ringback),
		read_impl.number_of_channels,
		read_impl.actual_samples_per_second, flags, NULL) == SWITCH_STATUS_SUCCESS
		&& switch_test_flag(&fh, SWITCH_FILE_OPEN)) {
		if (fh.private_info)
		{
			http_file_context_t* context = (http_file_context_t*)fh.private_info;
			if (context->cache_file)
			{
				ringback = strdup(context->cache_file);
			}
		}

		switch_core_file_close(&fh);

		if (fh.audio_buffer) {
			switch_buffer_destroy(&fh.audio_buffer);
		}

		if (fh.sp_audio_buffer) {
			switch_buffer_destroy(&fh.sp_audio_buffer);
		}
	}

	return ringback;
}

#define CR_AIDENOISE_GLOBAL_VARIABLE "aidenoise_enable"

/* vars.xml/global_setvar is the single runtime switch for new denoise attachments. */
static switch_bool_t cr_aidenoise_is_enabled(void)
{
	const char* value = switch_core_get_variable(CR_AIDENOISE_GLOBAL_VARIABLE);

	/* Preserve the pre-switch behavior during a rolling deployment. */
	return zstr(value) ? SWITCH_TRUE : switch_true(value);
}

static const char* cr_aidenoise_bleg_prefix(void)
{
	return cr_aidenoise_is_enabled() ? "execute_on_answer_aidenoise=aidenoise on," : "";
}

/*
 * A-leg: denoise what this session hears. B-leg: attach on answer via originate vars.
 * The global switch is checked before adding either attachment.
 */
static void cr_enable_aidenoise_aleg(switch_core_session_t* session, switch_caller_extension_t* extension)
{
	switch_channel_t* channel = switch_core_session_get_channel(session);

	if (!cr_aidenoise_is_enabled() ||
		switch_true(switch_channel_get_variable(channel, "aidenoise_aleg"))) {
		return;
	}
	switch_channel_set_variable(channel, "aidenoise_aleg", "true");
	if (extension) {
		switch_caller_extension_add_application(session, extension, "aidenoise", "on");
	}
	else {
		switch_core_session_execute_application(session, "aidenoise", "on");
	}
}

static const char* cr_dialstr_with_aidenoise(switch_core_session_t* session, const char* dialstr)
{
	if (!cr_aidenoise_is_enabled()) {
		return dialstr ? dialstr : "";
	}
	if (zstr(dialstr)) {
		return switch_core_session_sprintf(session, "{execute_on_answer_aidenoise=aidenoise on}");
	}
	if (dialstr[0] == '{') {
		return switch_core_session_sprintf(session, "{execute_on_answer_aidenoise=aidenoise on,%s", dialstr + 1);
	}
	return switch_core_session_sprintf(session, "{execute_on_answer_aidenoise=aidenoise on}%s", dialstr);
}

static void exec_apps(switch_core_session_t* session, switch_caller_extension_t* extension)
{
	while (switch_channel_get_state(switch_core_session_get_channel(session)) == CS_EXECUTE && extension->current_application) {
		switch_caller_application_t* current_application = extension->current_application;

		extension->current_application = extension->current_application->next;

		if (switch_core_session_execute_application(session,
			current_application->application_name,
			current_application->application_data) != SWITCH_STATUS_SUCCESS) {
			return;
		}
	}
}

static void bridgeapps(switch_core_session_t* session, switch_caller_extension_t* extension, const char* destination, const char* realdst, const char* flowdata, const char* tran_rb, switch_bool_t outside, const char* trunkname, const char* company_code)
{
	switch_bool_t ifsetcallerid = SWITCH_TRUE;
	switch_channel_t* channel = switch_core_session_get_channel(session);
	const char* short_channel_name = switch_channel_get_variable(channel, "short_channel_name");
	const char* sofia_profile_name=switch_channel_get_variable(channel, "sofia_profile_name");
	const char* call_number = NULL;
	if (outside)
		switch_channel_export_variable_var_check(channel, "_nolocal_short_channel_name", realdst, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
	else
		switch_channel_export_variable_var_check(channel, "_nolocal_short_channel_name", destination, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
	if (!zstr(company_code)) {
		switch_channel_export_variable_var_check(channel, "_nolocal_company_code", company_code, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
	}
	switch_caller_extension_add_application(session, extension, "export", switch_core_session_sprintf(session, "dialed_extension=%s", destination));

	switch_caller_extension_add_application(session, extension, "set", "call_timeout=60");
	switch_caller_extension_add_application(session, extension, "set", "hangup_after_bridge=true");
	switch_caller_extension_add_application(session, extension, "set", "continue_on_fail=true");
	cr_enable_aidenoise_aleg(session, extension);
	//switch_caller_extension_add_application(session, extension, "unset", "transfer_ringback");

	if (1)
	{
		const char* channel_name = switch_channel_get_variable(channel, "channel_name");
		int len;
		const char *ext_transferto = switch_channel_get_variable(channel, "ext_transferto");
		int auth_pass = cr_check_extcall_auth(channel, channel_name, outside, destination, realdst, company_code);
		if (!short_channel_name)
			short_channel_name = switch_channel_get_variable(channel, "real_caller");
		if (zstr(short_channel_name))
		{
			if (!zstr(channel_name))
			{
				char* ptr, * p;
				if ((ptr = strrchr(channel_name, '/')))
				{
					*ptr++ = '\0';
					if ((p = strchr(ptr, '@')))
						*p = '\0';
					call_number = ptr;
				}
				else
				{
					if ((p = strchr(channel_name, '@')))
						*p = '\0';
					call_number = channel_name;
				}
				switch_channel_export_variable_var_check(channel, "real_caller", call_number, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
				switch_channel_set_variable_var_check(channel, "short_channel_name", call_number, SWITCH_FALSE);
			}
		}
		else
		{
			switch_channel_export_variable_var_check(channel, "real_caller", short_channel_name, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
			call_number = short_channel_name;
		}
		if (outside)
		{
			if (ext_transferto)
			{
				switch_channel_export_variable_var_check(channel, "_nolocal_real_callee", realdst, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
			}
			else
			{
				switch_channel_export_variable_var_check(channel, "real_callee", realdst, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
				//if (!strchr(realdst, '_') && (len = strlen(realdst)) == 11)
				if ((len = strlen(realdst)) >= 11 && strncmp(realdst, company_code, strlen(company_code)))
				{
					char tmp[8] = "";
					strncpy(tmp, realdst, 7);
					switch_channel_export_variable_var_check(channel, "usrphone", realdst, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
					switch_channel_export_variable_var_check(channel, "usrphone_prefix", tmp, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
				}
			}
		}
		else
		{
			switch_event_t* event = NULL;
			if (ext_transferto)
			{
				switch_channel_export_variable_var_check(channel, "_nolocal_real_callee", destination, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
			}
			else
			{
				switch_channel_export_variable_var_check(channel, "real_callee", destination, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
			}
			//if (call_number && !strchr(call_number, '_') && (len = strlen(call_number)) == 11)
			if (call_number && (len = strlen(call_number)) == 11 && strncmp(call_number, company_code, strlen(company_code)))
			{
				char tmp[8] = "";
				strncpy(tmp, call_number, 7);
				switch_channel_export_variable_var_check(channel, "usrphone", call_number, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
				switch_channel_export_variable_var_check(channel, "usrphone_prefix", tmp, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
			}
			if (auth_pass == 0 && switch_event_create_subclass(&event, SWITCH_EVENT_CUSTOM, "callcenter::info") == SWITCH_STATUS_SUCCESS) {
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "CC-Type", "1");
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "CC-Action", "agent-offering");
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "CC-Agent", destination);
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "CC-Member-Session-UUID", switch_core_session_get_uuid(session));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "CC-Member-CID-Number", call_number);
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "CC-Member-Destination-Number", switch_channel_get_variable(channel, "cr_destination"));
				switch_event_fire(&event);
			}
		}
		if (auth_pass != 0)
		{
			char* failed_info = NULL;
			switch (auth_pass)
			{
			case 1:
				failed_info = switch_core_get_variable_pdup(nocolevel, switch_core_session_get_pool(session));
				break;
			case 2:
				failed_info = switch_core_get_variable_pdup(nolongcalllevel, switch_core_session_get_pool(session));
				break;
			case 3:
				failed_info = switch_core_get_variable_pdup(nointernationcalllevel, switch_core_session_get_pool(session));
				break;
			default:
				failed_info = switch_core_get_variable_pdup(unlawful_callin, switch_core_session_get_pool(session));
				break;
			}
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this call is not permitted! [%s]\n", destination);
			switch_caller_extension_add_application(session, extension, "sleep", "500");
			switch_caller_extension_add_application(session, extension, "playback", failed_info);
			return;
		}
	}
	if (outside)
	{
		char* sip_from = NULL;
		const char* gw_outbound_call_id = NULL;
		char* company_did = NULL;
		switch_bool_t is_rcd = SWITCH_FALSE, iflocalrb = cr_check_iflocalrb(trunkname);
		if (switch_true(switch_core_get_variable("global_rcd"))) {
			/*
			 * 外部中继呼叫默认录音，不受分机 obc_ifrecord 开关影响。
			 * obc_ifrecord 仅用于控制内部分机呼叫是否录音。
			 */
			/* 返回值归通道所有，不能 free */
			const char *record_filepath = switch_channel_get_variable_dup(channel, "record_filepath", SWITCH_FALSE, -1);
			if (zstr(record_filepath)) {
				char* default_rcd_mime = switch_core_get_variable("default_rcd_mime");
				const char* record_path = "/${strftime(%Y%m%d)}/${strftime(%Y%m%d%H%M%S)}_${destination_number}_${caller_id_number}_${dialed_extension}";
				switch_caller_extension_add_application(session, extension, "set", switch_core_session_sprintf(session,
					"init_record_filepath=$${record_dir}/df/%s%s.%s",
					company_code, record_path, zstr(default_rcd_mime) ? "wav" : default_rcd_mime));
			}
			/* 双声道单文件录音 */
			switch_caller_extension_add_application(session, extension, "set", "RECORD_STEREO=true");
			switch_caller_extension_add_application(session, extension, "set", "record_stereo=true");
			is_rcd = SWITCH_TRUE;
			if (iflocalrb)
			{
				switch_caller_extension_add_application(session, extension, "set", "execute_on_pre_bridge_record=cus_record_bridge_on");
			}
		}
		//switch_caller_extension_add_application(session, extension, "set", "bridge_early_media=true");

		gw_outbound_call_id = switch_channel_get_variable(channel, "cti_callid");
		if (zstr(gw_outbound_call_id))
		{
			ifsetcallerid = SWITCH_FALSE;
			gw_outbound_call_id = switch_channel_get_variable(channel, "gw_outbound_call_id");
		}
		if (zstr(gw_outbound_call_id))
			company_did = cr_get_company_did(company_code);
		if (gw_outbound_call_id)
		{
			if (!cr_check_phonenum_resource(gw_outbound_call_id, company_code) && !(ifsetcallerid == SWITCH_TRUE))//??????????????????????ж????
			{
				switch_caller_extension_add_application(session, extension, "sleep", "500");
				switch_caller_extension_add_application(session, extension, "playback", switch_core_get_variable(didisunavliable));
			}
			else {
				if (iflocalrb)
				{
					const char* ringback = switch_channel_get_variable(channel, "ringback");
					if (zstr(ringback))
					{
						switch_caller_extension_add_application(session, extension, "set", "ringback=$${vc_df_ring}");
					}
					sip_from = switch_mprintf(",origination_caller_id_number=%s,origination_caller_id_name=%s", gw_outbound_call_id, gw_outbound_call_id);

					switch_caller_extension_add_application(session, extension, "bridge",
						cr_dialstr_with_aidenoise(session, switch_core_session_sprintf(session,
						"%s[ignore_early_media=true%s]sofia/gateway/%s/%s",
						flowdata ? flowdata : "", sip_from ? sip_from : "", trunkname, destination)));
				}
				else
				{
					switch_channel_set_variable_var_check(channel, "ringback", NULL, SWITCH_FALSE);
					switch_caller_extension_add_application(session, extension, "set", "execute_on_post_bridge_end=cus_last_bridge_end");
					sip_from = switch_mprintf(",origination_caller_id_number=%s,origination_caller_id_name=%s", gw_outbound_call_id, gw_outbound_call_id);
					switch_caller_extension_add_application(session, extension, "bridge",
						cr_dialstr_with_aidenoise(session, switch_core_session_sprintf(session,
						"{ignore_early_media=false,execute_on_answer_bridge=cus_bridge_answer%s%s}%ssofia/gateway/%s/%s",
						sip_from ? sip_from : "",
						is_rcd ? ",execute_on_answer_record=cus_record_bridge_answer" : "",
						flowdata ? flowdata : "", trunkname, destination)));
				}
			}
		}
		else if (company_did)
		{
			if (!cr_check_phonenum_resource(company_did, company_code))
			{
				switch_caller_extension_add_application(session, extension, "sleep", "500");
				switch_caller_extension_add_application(session, extension, "playback", switch_core_get_variable(didisunavliable));
			}
			else {
				if (iflocalrb)
				{
					const char* ringback = switch_channel_get_variable(channel, "ringback");
					if (zstr(ringback))
					{
						switch_caller_extension_add_application(session, extension, "set", "ringback=$${vc_df_ring}");
					}
					sip_from = switch_mprintf(",origination_caller_id_number=%s", company_did);
					switch_caller_extension_add_application(session, extension, "bridge",
						cr_dialstr_with_aidenoise(session, switch_core_session_sprintf(session,
						"%s[ignore_early_media=true%s]sofia/gateway/%s/%s",
						flowdata ? flowdata : "", sip_from ? sip_from : "", trunkname, destination)));
				}
				else
				{
					switch_channel_set_variable_var_check(channel, "ringback", NULL, SWITCH_FALSE);
					switch_caller_extension_add_application(session, extension, "hash", "insert/${domain_name}-last_dial_ext/${djext}/${uuid}");
					switch_caller_extension_add_application(session, extension, "set", "execute_on_post_bridge_end=cus_last_bridge_end");
					sip_from = switch_mprintf(",origination_caller_id_number=%s", company_did);
					switch_caller_extension_add_application(session, extension, "bridge",
						cr_dialstr_with_aidenoise(session, switch_core_session_sprintf(session,
						"{ignore_early_media=false,execute_on_answer_bridge=cus_bridge_answer%s%s}%ssofia/gateway/%s/%s",
						sip_from ? sip_from : "",
						is_rcd ? ",execute_on_answer_record=cus_record_bridge_answer" : "",
						flowdata ? flowdata : "", trunkname, destination)));
				}
			}
		}
		else
		{
			switch_caller_extension_add_application(session, extension, "sleep", "500");
			switch_caller_extension_add_application(session, extension, "playback", switch_core_get_variable(didisunavliable));
		}
		switch_safe_free(sip_from);
		switch_safe_free(company_did);
	}
	else
	{
		switch_bool_t is_ob = SWITCH_FALSE;
		const char* display_number = NULL;
		const char* display_sip_number = NULL;
		char* real_contact = cr_get_contact(destination, &is_ob);
		const char* org_ringback = switch_channel_get_variable(channel, "ringback");
		const char* sip_display_number_1 = switch_channel_get_variable(channel, "sip_display_number_1");
		char* ringback = cr_getextpara(destination, "ring_music", session);

		if (zstr(ringback))
		{
			if (zstr(org_ringback))
			{
				//switch_caller_extension_add_application(session, extension, "set", "ringback=$${vc_df_ring}");
			}
		}
		else
		{
			int len_ringback = strlen(ringback);
			if (len_ringback > 10 && !strcmp(ringback + len_ringback - 9, ".httpfile"))
			{
				char* p = cr_get_ringback(session, ringback);
				switch_caller_extension_add_application(session, extension, "set", switch_core_session_sprintf(session, "ringback=%s", p));
				switch_safe_free(p);
			}
			else
			{
				switch_caller_extension_add_application(session, extension, "set", switch_core_session_sprintf(session, "ringback=%s", ringback));
			}
		}

		if (switch_true(switch_core_get_variable("global_rcd"))) {
			const char* ifrecord = switch_channel_get_variable(channel, "obc_ifrecord");
			if (!ifrecord || strcmp(ifrecord, "false")) {
				/* 返回值归通道所有，不能 free */
				const char *record_filepath = switch_channel_get_variable_dup(channel, "record_filepath", SWITCH_FALSE, -1);
				if (zstr(record_filepath)) {
					char* default_rcd_mime = switch_core_get_variable("default_rcd_mime");
					const char* record_path = "/${strftime(%Y%m%d)}/${strftime(%Y%m%d%H%M%S)}_${destination_number}_${caller_id_number}_${dialed_extension}";
					switch_caller_extension_add_application(session, extension, "set", switch_core_session_sprintf(session,
						"init_record_filepath=$${record_dir}/df/%s%s.%s",
						company_code, record_path, zstr(default_rcd_mime) ? "wav" : default_rcd_mime));
				}
				/* 双声道单文件录音 */
				switch_caller_extension_add_application(session, extension, "set", "RECORD_STEREO=true");
				switch_caller_extension_add_application(session, extension, "set", "record_stereo=true");
				switch_caller_extension_add_application(session, extension, "set", "execute_on_pre_bridge_record=cus_record_bridge_on");
			}
		}

		display_number = cr_get_display_number(short_channel_name ? short_channel_name : call_number, company_code);
		display_sip_number = cr_get_display_number(sip_display_number_1, company_code);

		if (sofia_profile_name && ((strcmp(sofia_profile_name, "internal") == 0) || (strcmp(sofia_profile_name, "outband") == 0)))
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
				"[callinoutroute-display] profile=%s company_code=%s short_channel_name=%s call_number=%s display_number=%s sip_display_number_1=%s display_sip_number=%s destination=%s\n",
				zstr(sofia_profile_name) ? "" : sofia_profile_name,
				zstr(company_code) ? "" : company_code,
				zstr(short_channel_name) ? "" : short_channel_name,
				zstr(call_number) ? "" : call_number,
				zstr(display_number) ? "" : display_number,
				zstr(sip_display_number_1) ? "" : sip_display_number_1,
				zstr(display_sip_number) ? "" : display_sip_number,
				zstr(destination) ? "" : destination);
			cr_export_caller_number(session, extension, display_number);
			cr_export_caller_number(session, extension, display_sip_number);
		}
		else {
			cr_export_caller_number(session, extension, call_number);
			cr_export_caller_number(session, extension, sip_display_number_1);
		}
        switch_caller_extension_add_application(session, extension, "hash", "insert/${domain_name}-last_dial_ext/${dialed_extension}/${uuid}");
        //switch_caller_extension_add_application(session, extension, "hash", "insert/${domain_name}-last_dial/${company_code}/${djext}");

        switch_caller_extension_add_application(session, extension, "set", switch_core_session_sprintf(session,"originate_timeout=%d",60));
		switch_caller_extension_add_application(session, extension, "bridge",
			cr_dialstr_with_aidenoise(session, switch_core_session_sprintf(session, "%s%s%s",
			is_ob ? "{ignore_early_media=true}" : "", flowdata ? flowdata : "", real_contact)));
		if (!zstr(ringback))
		{
			if (!zstr(org_ringback))
			{
				switch_caller_extension_add_application(session, extension, "set", switch_core_session_sprintf(session, "ringback=%s", org_ringback));
			}
			else
			{
				switch_caller_extension_add_application(session, extension, "unset", "ringback");
			}
		}
		switch_safe_free(real_contact);
		switch_safe_free(ringback);
	}

}

static void cr_dispose_hangup(switch_core_session_t* session, switch_caller_extension_t* extension, switch_bool_t outside)
{
	switch_channel_t* channel = switch_core_session_get_channel(session);
	const char* originate_disposition = switch_channel_get_variable(channel, "originate_disposition");

	if (!originate_disposition)
		return;
	if (!strcmp(originate_disposition, "USER_BUSY"))
	{
		switch_caller_extension_add_application(session, extension, "playback", switch_core_session_sprintf(session, "%s", switch_core_get_variable("vc_bridge_busy_path")));
		extension->current_application = extension->last_application;
	}
	else if (!strcmp(originate_disposition, "NO_ANSWER"))
	{
		switch_caller_extension_add_application(session, extension, "playback", switch_core_session_sprintf(session, "%s", switch_core_get_variable("vc_bridge_busy_path")));

		extension->current_application = extension->last_application;
	}
	else if (!strcmp(originate_disposition, "CALL_REJECTED"))
	{
		switch_caller_extension_add_application(session, extension, "playback", switch_core_session_sprintf(session, "%s", switch_core_get_variable("vc_bridge_busy_path")));
		extension->current_application = extension->last_application;
	}
	else
	{
		switch_caller_extension_add_application(session, extension, "playback", switch_core_session_sprintf(session, "%s", switch_core_get_variable("vc_user_unreach_path")));
		extension->current_application = extension->last_application;
	}
	exec_apps(session, extension);
}

static void cr_route_process(switch_core_session_t* session, cr_route_t* route, int time_match, const char* dest_num)
{
	switch_channel_t* channel = switch_core_session_get_channel(session);
	switch_caller_extension_t* extension = NULL;
	switch_caller_profile_t* caller_profile = NULL;

	if (!(caller_profile = switch_channel_get_caller_profile(channel))) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_ERROR, "Error Obtaining Profile!\n");
		return;
	}
	if ((extension = switch_caller_extension_new(session, "callinroute", caller_profile->destination_number)) == 0) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_CRIT, "Memory Error!\n");
		return;
	}
	switch_channel_set_variable(channel, "callin_process_mode", route->process_mode);
	if (time_match == 0)
	{
		if (!zstr(route->readvoice))
		{
			char* p = NULL;
			if ((p = strrchr(route->readvoice, '.')))
			{
				*p = '\0';
			}
			switch_caller_extension_add_application(session, extension, "sleep", "500");
			switch_caller_extension_add_application(session, extension, "playback", switch_core_session_sprintf(session, "%s.httpfile", route->readvoice));
			exec_apps(session, extension);
		}
		return;
	}

	cr_check_dtmfmode(dest_num, session, extension);
	cr_enable_aidenoise_aleg(session, extension);

	if (!strcmp(route->process_mode, "callin_toqueue"))
	{
		if (!zstr(route->process_defined))
		{
			/*
			 * sofia.c stores the normalized inbound number in
			 * sip_display_number_1, while caller_id_number and the caller
			 * profile still contain the original SIP From user (which may
			 * contain + or +86).  A direct bridge exports the normalized
			 * value, but callcenter originates the agent leg from the
			 * channel's caller-id variables.  Synchronize the normalized
			 * value before the member is inserted into the queue so that
			 * both the queued member and the agent leg use the same caller ID.
			 */
			{
				const char* queue_caller_number = switch_channel_get_variable(channel, "sip_display_number_1");
				if (!zstr(queue_caller_number)) {
					cr_set_channel_caller_number(session, channel, queue_caller_number);
				}
			}
			switch_caller_extension_add_application(session, extension, "set", "hangup_after_bridge=true");
			switch_caller_extension_add_application(session, extension, "callcenter", route->process_defined);
		}
	}
	else if (!strcmp(route->process_mode, "callin_toagi"))
	{
		if (!zstr(route->process_defined))
		{
			switch_caller_extension_add_application(session, extension, "socket", route->process_defined);
		}
	}
	else if (!strcmp(route->process_mode, "callin_tomrcp"))
	{
		if (!zstr(route->process_defined))
		{
			switch_caller_extension_add_application(session, extension, "lua", "mrcp.lua");
		}
	}
	else if (!strcmp(route->process_mode, "callin_tolua"))
	{
		if (!zstr(route->process_defined))
		{
			char* lua_path = NULL;
			lua_path = switch_core_session_sprintf(session, "%s%s.lua", switch_core_get_variable("ivrlua_path"), route->process_defined);
			switch_caller_extension_add_application(session, extension, "lua", lua_path);
		}
	}
	else if (!strcmp(route->process_mode, "callin_toivr"))
	{
		if (!zstr(route->process_defined))
		{
			char* ivr_path = NULL;
			int tries = 10, fd = -1;

			ivr_path = switch_core_session_sprintf(session, "%s%s.lua", switch_core_get_variable("ivrlua_path"), route->process_defined);

			while (--tries && fd) {
				fd = access(ivr_path, F_OK);
			}

			if (fd) {
				int ok = 0;
				char* http_ivr_server = switch_core_get_variable("http_ivr_server");
				tries = 3;
				while (--tries)
				{
					const char* curl_response_code = NULL;
					switch_caller_extension_add_application(session, extension, "set", "curl_timeout=2");
					extension->current_application = extension->last_application;
					switch_caller_extension_add_application(session, extension, "curl", switch_core_session_sprintf(session, "%s post Modal_id=%s", http_ivr_server, route->process_defined));
					exec_apps(session, extension);
					curl_response_code = switch_channel_get_variable(channel, "curl_response_code");
					switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "curl_response: %s\n", switch_channel_get_variable(channel, "curl_response_data"));
					if (curl_response_code && atoi(curl_response_code) == 200)
					{
						ok++;
						break;
					}
				}
				if (ok)
				{
					switch_caller_extension_add_application(session, extension, "lua", ivr_path);
					extension->current_application = extension->last_application;
				}
			}
			else
			{
				switch_caller_extension_add_application(session, extension, "lua", ivr_path);
			}
		}
	}
	else if (!strcmp(route->process_mode, "callin_transto_ext"))
	{
		if (!zstr(route->process_defined))
		{
			//bridgeapps(session, extension, route->process_defined, NULL, "[b_calltype=1]", "", SWITCH_FALSE, NULL, switch_channel_get_variable(channel, "company_code"));
			exec_apps(session, extension);
			cr_bridge_process(session, route->process_defined, SWITCH_FALSE, NULL, NULL);
			return;
		}
	}
	else if (!strcmp(route->process_mode, "callin_transto_outline"))
	{
		if (!zstr(route->process_defined))
		{

			char src[40];
			char* ret;
			const char* caller_id_number;
			const char* outbound_destination;
			char* trunkid = NULL, * rpdst = NULL;
			const char* use_gateway;
			switch_copy_string(src, route->process_defined, sizeof(src));
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, route->process_defined);
			ret = strstr(src, "L");
			if (ret != NULL)
			{
				caller_id_number = switch_channel_get_variable(channel, "caller_id_number");
				if (!zstr(caller_id_number))
				{
					switch_channel_set_variable(channel, "cti_callid", caller_id_number);
				}
				route->process_defined = switch_core_session_strdup(session, ++ret);
				switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "process_defined [%s] callerid [%s]", route->process_defined, caller_id_number);
			}


			outbound_destination = cr_normalize_mobile_destination(
				session, route->process_defined, switch_channel_get_variable(channel, "company_code"));
			use_gateway = switch_channel_get_variable(channel, "use_gateway");
			if (zstr(use_gateway))
			{

				trunkid = cr_get_trunk((char*)outbound_destination, &rpdst, route->company_code);
			}
			else
			{
				cr_get_trunk_by_id(use_gateway, (char*)outbound_destination, &rpdst, route->company_code);
			}

			bridgeapps(session, extension, zstr(rpdst) ? outbound_destination : rpdst, outbound_destination, "[b_calltype=1]", "", SWITCH_TRUE,
				!zstr(use_gateway) ? use_gateway : (!zstr(trunkid) ? trunkid : ""), switch_channel_get_variable(channel, "company_code"));
			switch_safe_free(trunkid);
			switch_safe_free(rpdst);
		}
	}
	else if (!strcmp(route->process_mode, "callin_tovoice"))
	{
		if (!zstr(route->process_defined))
		{
			char* p = NULL;
			if ((p = strrchr(route->process_defined, '.')))
			{
				*p = '\0';
			}
			switch_caller_extension_add_application(session, extension, "sleep", "500");
			switch_caller_extension_add_application(session, extension, "playback", switch_core_session_sprintf(session, "%s.httpfile", route->process_defined));
		}
	}
	else if (!strcmp(route->process_mode, "callin_torecord"))
	{
		const char* record_path = "/${strftime(%Y%m%d)}/${strftime(%Y%m%d%H%M%S)}_${destination_number}_${caller_id_number}";
		char* default_rcd_mime = switch_core_get_variable("default_rcd_mime");
		const char* short_channel_name = switch_channel_get_variable(channel, "short_channel_name");
		/*char *f_path = switch_core_session_sprintf(session, "$${record_dir}/vm/%s%s.%s",
			route->company_code, record_path, zstr(default_rcd_mime) ? "wav" : default_rcd_mime);*/
		char* df_vm_intro = switch_core_get_variable("vc_df_vm_intro");
		char* df_vm_review = switch_core_get_variable("vc_df_vm_review");
		char* df_vm_beep = switch_core_get_variable("vc_df_vm_beep");
		switch_caller_extension_add_application(session, extension, "sleep", "500");
		if (!zstr(df_vm_intro))
			switch_caller_extension_add_application(session, extension, "playback", switch_core_session_sprintf(session, "%s", df_vm_intro));
		switch_caller_extension_add_application(session, extension, "set", switch_core_session_sprintf(session, "leavemsg_filepath=$${record_dir}/vm/%s%s.%s",
			route->company_code, record_path, zstr(default_rcd_mime) ? "wav" : default_rcd_mime));
		switch_caller_extension_add_application(session, extension, "set", switch_core_session_sprintf(session, "leavemsg_start=${strepoch()}"));
		switch_caller_extension_add_application(session, extension, "sleep", "500");
		if (!zstr(df_vm_beep))
			switch_caller_extension_add_application(session, extension, "playback", switch_core_session_sprintf(session, "%s", df_vm_beep));
		switch_caller_extension_add_application(session, extension, "record_session", "${leavemsg_filepath}");
		switch_caller_extension_add_application(session, extension, "conference", switch_core_session_sprintf(session, "vm_%s@for_vm++flags{endconf|moderator|nomoh}",
			short_channel_name ? short_channel_name : switch_channel_get_variable(channel, "caller_id_number")));
		switch_caller_extension_add_application(session, extension, "stop_record_session", "${leavemsg_filepath}");
		switch_caller_extension_add_application(session, extension, "cus_play_and_get_digits", switch_core_session_sprintf(session,
			"1 1 1 15000 # %s 1 silence_stream://250 torecordputkey \\d+",
			df_vm_review ? df_vm_review : ""));
		switch_caller_extension_add_application(session, extension, "transfer", "1 xml vc_recorder");
	}
	else if (!strcmp(route->process_mode, "callin_torebot"))
	{
		if (!zstr(route->process_defined))
		{
			switch_channel_set_variable(channel, "process_defined", route->process_defined);
			switch_ivr_session_transfer(session, "", "XML", "torebot");
		}
		else {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "not set robot flow!\n");
		}
	}
	else if (!strcmp(route->process_mode, "callin_toyurebot"))
	{
		if (!zstr(route->process_defined))
		{
			switch_channel_set_variable(channel, "process_defined", route->process_defined);
			switch_ivr_session_transfer(session, "", "XML", "toyurebot");
		}
		else {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "yu not set robot flow!\n");
		}
	}
	else if (!strcmp(route->process_mode, "callin_vextmto_outline"))
	{

	}
	else if (!strcmp(route->process_mode, "callin_autotrans"))
	{

	}
	else if (!strcmp(route->process_mode, "callin_m_trans"))
	{

	}
	else if (!strcmp(route->process_mode, "callin_tovipagent"))
	{

	}
	else if (!strcmp(route->process_mode, "callin_tovmail"))
	{

	}

	exec_apps(session, extension);
	if (0 && time_match && (!strcmp(route->process_mode, "callin_transto_outline") || !strcmp(route->process_mode, "callin_transto_ext")))
	{
		cr_dispose_hangup(session, extension, SWITCH_FALSE);
	}

	return;
}

#define setroute(_r, _var, _val) _r->_var = switch_core_session_strdup(session, _val)

#define CR_DESC "callinroute"
#define CR_USAGE "destination_number"

/*
 * Inbound calls do not carry a company_code before their callin route is
 * loaded.  Since callin routes are now stored as callin_<company>_<did>,
 * resolve that missing value from the key name first.  Never select an
 * arbitrary route when the same DID belongs to more than one company.
 */
static const char *cr_get_callin_company_code(switch_core_session_t *session, const char *dest_num)
{
	hiredis_resp_t resps = { 0 };
	char *cmd = NULL;
	char *company_code = NULL;
	const char *key;
	size_t key_len, did_len, company_len;

	if (zstr(dest_num)) {
		return NULL;
	}

	cmd = switch_mprintf("default keys callin_*_%q", dest_num);
	raw_api(cmd, NULL, NULL, &resps);
	switch_safe_free(cmd);

	if (!resps.resp || resps.count != 1 || zstr(resps.resp[0])) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
			"Unable to uniquely resolve company code for callin DID [%s], matched routes: %lu\n",
			dest_num, (unsigned long)resps.count);
		goto done;
	}

	key = resps.resp[0];
	key_len = strlen(key);
	did_len = strlen(dest_num);
	if (key_len <= strlen("callin__") + did_len ||
		strncmp(key, "callin_", strlen("callin_")) ||
		strcmp(key + key_len - did_len, dest_num) ||
		key[key_len - did_len - 1] != '_') {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
			"Invalid tenant-scoped callin route key [%s]\n", key);
		goto done;
	}

	company_len = key_len - strlen("callin_") - did_len - 1;
	company_code = switch_core_session_alloc(session, company_len + 1);
	memcpy(company_code, key + strlen("callin_"), company_len);
	company_code[company_len] = '\0';

done:
	free_resps(&resps);
	return company_code;
}

SWITCH_STANDARD_APP(callinroute_function)
{
	char* mydata = NULL;
	cr_route_t* route;
	const char* dest_num = NULL;
	switch_channel_t* channel = switch_core_session_get_channel(session);
	const char* channel_name = switch_channel_get_variable(channel, "channel_name");
	const char* company_code = switch_channel_get_variable(channel, "company_code");
	cr_caller_t caller = { 0 };
	hiredis_resp_t resps_1 = { 0 };
	char* cmd = NULL;
	switch_bool_t ivrchans_check = SWITCH_FALSE;
	const char* call_tracks = switch_channel_get_variable(channel, "call_tracks");
	char* new_call_tracks = NULL;
	if (!zstr(call_tracks))
		new_call_tracks = switch_mprintf("%s,%s", call_tracks, "callinroute");
	else
		new_call_tracks = switch_mprintf("%s", "callinroute");
	switch_channel_set_variable(channel, "call_tracks", new_call_tracks);
	switch_safe_free(new_call_tracks);
	if (!zstr(data)) {
		mydata = switch_core_session_strdup(session, data);
	}
	else {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "No Destination number provided\n");
		goto end;
	}

	if (!mydata) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Route not found!\n");
		goto end;
	}
	else
		dest_num = mydata;

	if (!zstr(channel_name))
	{
		cr_get_caller(&caller, channel_name);
		if (!zstr(caller.username))
		{
			if (!check_sys_blacklist(caller.username, 1, caller.caller_type))
			{
				switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this call is not permitted! [%s]\n", caller.username);
				switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
				switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(unlawful_callin, switch_core_session_get_pool(session)), NULL);
				goto end;
			}
		}
		else
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Olny internal and external profile supported! [%s]\n", channel_name);
			goto end;
		}
	}
	else
	{
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Pbx inner error!\n");
		goto end;
	}

	if (!(route = switch_core_session_alloc(session, sizeof(cr_route_t)))) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_CRIT, "Alloc Failure\n");
		goto end;
	}

	if (zstr(company_code)) {
		company_code = cr_get_callin_company_code(session, dest_num);
		if (!zstr(company_code)) {
			switch_channel_set_variable(channel, "company_code", company_code);
		}
		else {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
				"Company code is required to find callin route [%s]\n", dest_num);
			goto end;
		}
	}

	cmd = switch_mprintf("default hmget callin_%q_%q callinrouteid timeid excutime proirety createmode routerline routername optextra "
		"match_callergroup match_callerid match_callerlen match_callednum match_calledlen replace_callerid replace_calledtrim "
		"replace_calledappend extracalledlen ifread_extracalled readvoice moh process_mode process_defined callbackurl company_code",
		company_code, dest_num);
	raw_api(cmd, NULL, NULL, &resps_1);
	switch_safe_free(cmd);
	if (resps_1.resp && resps_1.count == 24)
	{
		int time_match = 1;

		if (!zstr(resps_1.resp[9]) && strncmp(caller.username, resps_1.resp[9], strlen(resps_1.resp[9])))
		{
			goto route_nochans_end;
		}

		route->callinrouteid = switch_core_session_strdup(session, resps_1.resp[0]);
		route->timeid = switch_core_session_strdup(session, resps_1.resp[1]);
		route->excutime = switch_safe_atoi(resps_1.resp[2], 0);
		route->proirety = switch_safe_atoi(resps_1.resp[3], 0);
		route->createmode = switch_safe_atoi(resps_1.resp[4], 0);
		route->routerline = switch_core_session_strdup(session, resps_1.resp[5]);
		route->routername = switch_core_session_strdup(session, resps_1.resp[6]);
		route->optextra = switch_core_session_strdup(session, resps_1.resp[7]);
		route->match_callergroup = switch_core_session_strdup(session, resps_1.resp[8]);
		route->match_callerid = switch_core_session_strdup(session, resps_1.resp[9]);
		route->match_callerlen = switch_safe_atoi(resps_1.resp[10], 0);
		route->match_callednum = switch_core_session_strdup(session, resps_1.resp[11]);
		route->match_calledlen = switch_safe_atoi(resps_1.resp[12], 0);
		route->replace_callerid = switch_core_session_strdup(session, resps_1.resp[13]);
		route->replace_calledtrim = switch_core_session_strdup(session, resps_1.resp[14]);
		route->replace_calledappend = switch_core_session_strdup(session, resps_1.resp[15]);
		route->extracalledlen = switch_safe_atoi(resps_1.resp[16], 0);
		route->ifread_extracalled = switch_safe_atoi(resps_1.resp[17], 0);
		route->readvoice = switch_core_session_strdup(session, resps_1.resp[18]);
		route->moh = switch_core_session_strdup(session, resps_1.resp[19]);
		route->process_mode = switch_core_session_strdup(session, resps_1.resp[20]);
		route->process_defined = switch_core_session_strdup(session, resps_1.resp[21]);
		route->callbackurl = switch_core_session_strdup(session, resps_1.resp[22]);
		route->company_code = switch_core_session_strdup(session, resps_1.resp[23]);

		switch_channel_export_variable_var_check(channel, "company_code", route->company_code, SWITCH_EXPORT_VARS_VARIABLE, SWITCH_FALSE);
		if (zstr(route->company_code) || !check_company_status(route->company_code) || !cr_check_phonenum_resource(route->match_callednum, route->company_code))
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this number [%s] is unavailable!\n", route->match_callednum);
			switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
			switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(didisunavliable, switch_core_session_get_pool(session)), NULL);
			goto route_nochans_end;
		}

		if (enchans && !cr_check_ivrchans(0, route->company_code, switch_core_session_get_uuid(session)))
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, callinroute limit is reached! [%s]\n", caller.username);
			switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
			switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(full_callin, switch_core_session_get_pool(session)), NULL);
			goto route_end;
		}
		ivrchans_check = SWITCH_TRUE;

		if (!check_blacklist(caller.username, 1, caller.caller_type, route->company_code))
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this call is not permitted! [%s]\n", caller.username);
			switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
			switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(unlawful_callin, switch_core_session_get_pool(session)), NULL);
			goto route_end;
		}

		if (caller.caller_type == 0)
		{
			const char* display_number = cr_get_display_number(caller.username, route->company_code);
			const char* caller_id_number = switch_channel_get_variable(channel, "caller_id_number");
			const char* effective_caller_id_number = switch_channel_get_variable(channel, "effective_caller_id_number");

			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
				"[callinoutroute-internal-display] company_code=%s caller_username=%s display_number=%s caller_id_number_before=%s effective_caller_id_number_before=%s dest_num=%s process_mode=%s process_defined=%s\n",
				zstr(route->company_code) ? "" : route->company_code,
				zstr(caller.username) ? "" : caller.username,
				zstr(display_number) ? "" : display_number,
				zstr(caller_id_number) ? "" : caller_id_number,
				zstr(effective_caller_id_number) ? "" : effective_caller_id_number,
				zstr(dest_num) ? "" : dest_num,
				zstr(route->process_mode) ? "" : route->process_mode,
				zstr(route->process_defined) ? "" : route->process_defined);

			cr_set_channel_caller_number(session, channel, display_number);
		}

		if (route->excutime < 3)
		{
			int match = 1;
			hiredis_resp_t resps_2 = { 0 };
			cmd = switch_mprintf("default smembers times_%q", route->timeid);
			raw_api(cmd, NULL, NULL, &resps_2);
			switch_safe_free(cmd);
			if (resps_2.resp)
			{
				char** cmds = NULL;
				hiredis_resp_t** respss = NULL;
				switch_size_t loop_c = resps_2.count;
				if (globals.max_redis_op && loop_c > globals.max_redis_op)
				{
					loop_c = globals.max_redis_op;
				}
				switch_zmalloc(cmds, loop_c * sizeof(const char*));
				switch_zmalloc(respss, loop_c * sizeof(hiredis_resp_t*));
				for (switch_size_t i = 0; i < loop_c; i++)
				{
					switch_zmalloc(respss[i], sizeof(hiredis_resp_t));
					if (resps_2.resp[i])
						cmds[i] = switch_mprintf("hmget %q date_time mday wday time_of_day", resps_2.resp[i]);
				}
				raw_pipe_api("default", cmds, NULL, respss, loop_c);
				for (switch_size_t i = 0; i < loop_c; i++)
				{
					hiredis_resp_t* resps_3 = respss[i];
					int offset = 0;
					int* t_offset;
					const char* tzoff = NULL, * tzname_ = NULL;
					cr_time_cdt_t cdt = { 0 };

					if (!resps_3 || !resps_3->resp || resps_3->count != 4)
					{
						continue;
					}

					check_tz();
					t_offset = tzoff ? &offset : NULL;
					cdt.date_time = resps_3->resp[0];
					cdt.mday = resps_3->resp[1];
					cdt.wday = resps_3->resp[2];
					cdt.time_of_day = resps_3->resp[3];
					if ((match = sr_cus_datetime_check(&cdt, t_offset, tzname_)) == 1) {
						break;
					}
				}
				for (switch_size_t i = 0; i < loop_c; i++)
				{
					free_resps(respss[i]);
					switch_safe_free(respss[i]);
					switch_safe_free(cmds[i]);
				}
				switch_safe_free(cmds);
				switch_safe_free(respss);

			}
			free_resps(&resps_2);

			if (route->excutime == 1)
				time_match = match;
			else
				time_match = (1 - match);
		}

		if (time_match == 0) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_INFO, "This call is not permitted at this time! [%s]\n", caller.username);
		}

		cr_route_process(session, route, time_match, dest_num);

	route_end:
		if (enchans && ivrchans_check) {
			cr_del_ivrchans(0, route->company_code, switch_core_session_get_uuid(session));
		}
	}

route_nochans_end:
	free_resps(&resps_1);

	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE, "%s has executed the last cr instruction\n", switch_channel_get_name(channel));

end:

	return;
}

#define COR_DESC "calloutroute"
#define COR_USAGE "destination_number"

SWITCH_STANDARD_APP(calloutroute_function)
{
	char* argv[2] = { 0 };
	char* mydata = NULL;
	char* dest_num, * flowdata, * ex_flowdata, * trunkid, * rpdst;
	switch_channel_t* channel = switch_core_session_get_channel(session);
	const char* use_gateway = switch_channel_get_variable(channel, "use_gateway");
	const char* cti_gateway = switch_channel_get_variable(channel, "cti_gateway");
	const char* call_tracks = switch_channel_get_variable(channel, "call_tracks");
	const char* company_code = NULL;
	switch_bool_t ivrchans_check = SWITCH_FALSE;
	char* new_call_tracks = NULL;
	dest_num = ex_flowdata = trunkid = rpdst = NULL;
	if (!zstr(call_tracks))
		new_call_tracks = switch_mprintf("%s,%s", call_tracks, "calloutroute");
	else
		new_call_tracks = switch_mprintf("%s", "calloutroute");
	switch_channel_set_variable(channel, "call_tracks", new_call_tracks);
	switch_safe_free(new_call_tracks);
	if (!zstr(data)) {
		mydata = switch_core_session_strdup(session, data);
		switch_separate_string(mydata, ' ', argv, (sizeof(argv) / sizeof(argv[0])));
	}
	else {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "No Destination number provided\n");
		goto nochans_end;
	}

	if (!argv[0]) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Route not found!\n");
		goto nochans_end;
	}
	else
	{
		int pass = 1;
		dest_num = argv[0];
		company_code = switch_channel_get_variable(channel, "company_code");
		dest_num = (char*)cr_normalize_mobile_destination(session, dest_num, company_code);
		if (zstr(company_code) || !check_company_status(company_code))
		{
			pass = 0;
		}
		else if (!check_sys_blacklist(dest_num, 2, 1))
		{
			pass = 0;
		}
		else if (!check_blacklist(dest_num, 2, 1, company_code))
		{
			pass = 0;
		}
		if (pass == 0)
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this call is not permitted! [%s]\n", dest_num);
			switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
			switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(unlawful_callout, switch_core_session_get_pool(session)), NULL);
			goto nochans_end;
		}
		else if (enchans && !cr_check_ivrchans(1, company_code, switch_core_session_get_uuid(session)))
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, calloutroute limit is reached! [%s]\n", company_code);
			switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
			switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(full_callout, switch_core_session_get_pool(session)), NULL);
			goto end;
		}
		ivrchans_check = SWITCH_TRUE;
	}

	if (!zstr(cti_gateway))
	{
		cr_get_trunk_by_id(cti_gateway, dest_num, &rpdst, company_code);
	}
	else if (!zstr(use_gateway)) {
		cr_get_trunk_by_id(use_gateway, dest_num, &rpdst, company_code);
	}
	else
	{
		trunkid = cr_get_trunk(dest_num, &rpdst, company_code);
	}

	if (!zstr(rpdst)) {
		switch_caller_extension_t* extension = NULL;
		switch_caller_profile_t* caller_profile = NULL;
		if (!(caller_profile = switch_channel_get_caller_profile(channel))) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_ERROR, "Error Obtaining Profile!\n");
			goto end;
		}
		if ((extension = switch_caller_extension_new(session, "calloutroute", caller_profile->destination_number)) == 0) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_CRIT, "Memory Error!\n");
			goto end;
		}

		flowdata = argv[1];
		if (!flowdata || !strstr(flowdata, "b_calltype=")) {
			ex_flowdata = switch_mprintf("%s[b_calltype=3]", flowdata ? flowdata : "");
		}

		bridgeapps(session, extension, rpdst, dest_num, ex_flowdata ? ex_flowdata : flowdata, "", SWITCH_TRUE,
			trunkid ? trunkid : (cti_gateway ? cti_gateway : (use_gateway ? use_gateway : "")), company_code);
		exec_apps(session, extension);
		if (0)
			cr_dispose_hangup(session, extension, SWITCH_TRUE);
	}
	else {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "No gateway find, abort route!\n");
		switch_channel_set_variable(channel, "real_callee", dest_num);
		//cr_del_ivrchans(1, company_code, switch_core_session_get_uuid(session));
		//switch_channel_hangup(channel, SWITCH_CAUSE_NO_ROUTE_DESTINATION);
		//goto nochans_end;
	}
end:
	if (enchans && ivrchans_check) {
		cr_del_ivrchans(1, company_code, switch_core_session_get_uuid(session));
	}
nochans_end:
	switch_channel_set_variable(channel, "cti_callid", NULL);
	switch_channel_set_variable(channel, "cti_gateway", NULL);
	switch_safe_free(trunkid);
	switch_safe_free(rpdst);
	switch_safe_free(ex_flowdata);

	return;
}

#define EXTCOR_DESC "extcalloutroute"
SWITCH_STANDARD_APP(extcalloutroute_function)
{
	char* argv[2] = { 0 };
	char* mydata = NULL;
	char* dest_num, * flowdata, * ex_flowdata, * trunkid, * rpdst;
	switch_channel_t* channel = switch_core_session_get_channel(session);
	const char* call_tracks = switch_channel_get_variable(channel, "call_tracks");
	const char* company_code = NULL;
	switch_bool_t ivrchans_check = SWITCH_FALSE, outside = SWITCH_FALSE;
	char* new_call_tracks = NULL;
	dest_num = flowdata = ex_flowdata = trunkid = rpdst = NULL;
	if (!zstr(call_tracks))
		new_call_tracks = switch_mprintf("%s,%s", call_tracks, "calloutroute");
	else
		new_call_tracks = switch_mprintf("%s", "calloutroute");
	switch_channel_set_variable(channel, "call_tracks", new_call_tracks);
	switch_safe_free(new_call_tracks);
	if (!zstr(data)) {
		mydata = switch_core_session_strdup(session, data);
		switch_separate_string(mydata, ' ', argv, (sizeof(argv) / sizeof(argv[0])));
	}
	else {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "No Destination number provided\n");
		goto nochans_end;
	}

	if (!argv[0]) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Route not found!\n");
		goto nochans_end;
	}
	else
	{
		int pass = 1;
		dest_num = argv[0];
		company_code = switch_channel_get_variable(channel, "company_code");
		dest_num = (char*)cr_normalize_mobile_destination(session, dest_num, company_code);

		if (zstr(company_code) || !check_company_status(company_code))
		{
			pass = 0;
		}
		if (pass == 1)
		{
			switch_bool_t if_ext = cr_check_if_ext(dest_num, company_code);
			if (!if_ext)
			{
				outside = SWITCH_TRUE;
				if (!check_sys_blacklist(dest_num, 2, 1))
				{
					pass = 0;
				}
				else if (!check_blacklist(dest_num, 2, 1, company_code))
				{
					pass = 0;
				}
				if (pass == 0)
				{
					switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this call is not permitted! [%s]\n", dest_num);
					switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
					switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(unlawful_callout, switch_core_session_get_pool(session)), NULL);
					goto nochans_end;
				}
				else if (enchans && !cr_check_ivrchans(1, company_code, switch_core_session_get_uuid(session)))
				{
					switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, calloutroute limit is reached! [%s]\n", company_code);
					switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
					switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(full_callout, switch_core_session_get_pool(session)), NULL);
					goto end;
				}
				ivrchans_check = SWITCH_TRUE;
			}
		}
		else
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this call is not permitted! [%s]\n", dest_num);
			switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
			switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(unlawful_callout, switch_core_session_get_pool(session)), NULL);
			goto nochans_end;
		}
	}

	if (outside)
	{
		const char* use_gateway = switch_channel_get_variable(channel, "use_gateway");
		const char* cti_gateway = switch_channel_get_variable(channel, "cti_gateway");
		if (!zstr(cti_gateway))
		{
			cr_get_trunk_by_id(cti_gateway, dest_num, &rpdst, company_code);
		}
		else if (!zstr(use_gateway)) {
			cr_get_trunk_by_id(use_gateway, dest_num, &rpdst, company_code);
		}
		else
		{
			trunkid = cr_get_trunk(dest_num, &rpdst, company_code);
		}

		if (!zstr(rpdst)) {
			switch_caller_extension_t* extension = NULL;
			switch_caller_profile_t* caller_profile = NULL;
			if (!(caller_profile = switch_channel_get_caller_profile(channel))) {
				switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_ERROR, "Error Obtaining Profile!\n");
				goto end;
			}
			if ((extension = switch_caller_extension_new(session, "calloutroute", caller_profile->destination_number)) == 0) {
				switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_CRIT, "Memory Error!\n");
				goto end;
			}

			flowdata = argv[1];
			if (!flowdata || !strstr(flowdata, "b_calltype=")) {
				ex_flowdata = switch_mprintf("%s[b_calltype=3]", flowdata ? flowdata : "");
			}

			bridgeapps(session, extension, rpdst, dest_num, ex_flowdata ? ex_flowdata : flowdata, "", SWITCH_TRUE,
				trunkid ? trunkid : (cti_gateway ? cti_gateway : (use_gateway ? use_gateway : "")), company_code);
			exec_apps(session, extension);
			if (0)
				cr_dispose_hangup(session, extension, SWITCH_TRUE);
		}
		else {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "No gateway find, abort route!\n");
			switch_channel_set_variable(channel, "real_callee", dest_num);
			//cr_del_ivrchans(1, company_code, switch_core_session_get_uuid(session));
			//switch_channel_hangup(channel, SWITCH_CAUSE_NO_ROUTE_DESTINATION);
			//goto nochans_end;
		}
	}
	else {
		cr_bridge_process(session, switch_core_session_sprintf(session, "%s%s", company_code, dest_num), SWITCH_FALSE, flowdata, NULL);
	}
	
end:
	if (enchans && ivrchans_check) {
		cr_del_ivrchans(1, company_code, switch_core_session_get_uuid(session));
	}
nochans_end:
	if (outside)
	{
		switch_channel_set_variable(channel, "cti_callid", NULL);
		switch_channel_set_variable(channel, "cti_gateway", NULL);
		switch_safe_free(trunkid);
		switch_safe_free(rpdst);
	}
	switch_safe_free(ex_flowdata);

	return;
}

#define CD_DESC "c_deflect"
#define CD_USAGE "destination_number"

SWITCH_STANDARD_APP(c_deflect_function)
{
	char* argv[2] = { 0 };
	char* mydata = NULL;
	char* dest_num, * ex_flowdata, * trunkid, * rpdst;//*flowdata,
	switch_channel_t* channel = switch_core_session_get_channel(session);
	const char* use_gateway = switch_channel_get_variable(channel, "use_gateway");
	const char* cti_gateway = switch_channel_get_variable(channel, "cti_gateway");
	const char* call_tracks = switch_channel_get_variable(channel, "call_tracks");
	const char* company_code = NULL;
	switch_bool_t ivrchans_check = SWITCH_FALSE;
	char* new_call_tracks = NULL;
	dest_num = ex_flowdata = trunkid = rpdst = NULL;
	if (!zstr(call_tracks))
		new_call_tracks = switch_mprintf("%s,%s", call_tracks, "c_deflect");
	else
		new_call_tracks = switch_mprintf("%s", "c_deflect");
	switch_channel_set_variable(channel, "call_tracks", new_call_tracks);
	switch_safe_free(new_call_tracks);
	if (!zstr(data)) {
		mydata = switch_core_session_strdup(session, data);
		switch_separate_string(mydata, ' ', argv, (sizeof(argv) / sizeof(argv[0])));
	}
	else {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "No Destination number provided\n");
		goto nochans_end;
	}

	if (!argv[0]) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Route not found!\n");
		goto nochans_end;
	}
	else
	{
		int pass = 1;
		dest_num = argv[0];
		company_code = switch_channel_get_variable(channel, "company_code");
		dest_num = (char*)cr_normalize_mobile_destination(session, dest_num, company_code);
		if (zstr(company_code) || !check_company_status(company_code))
		{
			pass = 0;
		}
		else if (!check_sys_blacklist(dest_num, 2, 1))
		{
			pass = 0;
		}
		else if (!check_blacklist(dest_num, 2, 1, company_code))
		{
			pass = 0;
		}
		if (pass == 0)
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this call is not permitted! [%s]\n", dest_num);
			switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
			switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(unlawful_callout, switch_core_session_get_pool(session)), NULL);
			goto nochans_end;
		}
		else if (enchans && !cr_check_ivrchans(1, company_code, switch_core_session_get_uuid(session)))
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, c_deflect limit is reached! [%s]\n", company_code);
			switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
			switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(full_callout, switch_core_session_get_pool(session)), NULL);
			goto end;
		}
		ivrchans_check = SWITCH_TRUE;
	}

	if (!zstr(cti_gateway))
	{
		cr_get_trunk_ipaddr_by_id(cti_gateway, dest_num, &rpdst, company_code);
	}
	else if (!zstr(use_gateway)) {
		cr_get_trunk_ipaddr_by_id(use_gateway, dest_num, &rpdst, company_code);
	}
	else
	{
		cr_get_trunk_ipaddr(dest_num, &rpdst, company_code);
	}

	if (!zstr(rpdst)) {
		switch_caller_extension_t* extension = NULL;
		switch_caller_profile_t* caller_profile = NULL;
		if (!(caller_profile = switch_channel_get_caller_profile(channel))) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_ERROR, "Error Obtaining Profile!\n");
			goto end;
		}
		if ((extension = switch_caller_extension_new(session, "c_deflect", caller_profile->destination_number)) == 0) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_CRIT, "Memory Error!\n");
			goto end;
		}
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "refering to %s\n", rpdst);
		switch_core_session_execute_application(session, "deflect", rpdst);
		if (0)
			cr_dispose_hangup(session, extension, SWITCH_TRUE);
	}
	else {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "No gateway find, abort route!\n");
		switch_channel_set_variable(channel, "real_callee", dest_num);
		//cr_del_ivrchans(1, company_code, switch_core_session_get_uuid(session));
		//switch_channel_hangup(channel, SWITCH_CAUSE_NO_ROUTE_DESTINATION);
		//goto nochans_end;
	}
end:
	if (enchans && ivrchans_check) {
		cr_del_ivrchans(1, company_code, switch_core_session_get_uuid(session));
	}
nochans_end:
	switch_channel_set_variable(channel, "cti_callid", NULL);
	switch_channel_set_variable(channel, "cti_gateway", NULL);
	switch_safe_free(trunkid);
	switch_safe_free(rpdst);
	switch_safe_free(ex_flowdata);

	return;
}

#define TRANSFERIVR_DESC "transferivr"
#define TRANSFERIVR_USAGE "ivrid"

SWITCH_STANDARD_APP(transferivr_function)
{
	char* mydata = NULL;
	const char* ivrid = NULL;
	switch_channel_t* channel = switch_core_session_get_channel(session);

	const char* call_tracks = switch_channel_get_variable(channel, "call_tracks");
	char* new_call_tracks = NULL;
	if (!zstr(call_tracks))
		new_call_tracks = switch_mprintf("%s,%s", call_tracks, "transferivr");
	else
		new_call_tracks = switch_mprintf("%s", "transferivr");
	switch_channel_set_variable(channel, "call_tracks", new_call_tracks);
	switch_safe_free(new_call_tracks);
	if (!zstr(data)) {
		mydata = switch_core_session_strdup(session, data);
	}
	else {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "No Ivr id provided\n");
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "No Ivr id provided\n");
		goto end;
	}

	ivrid = mydata;

	if (zstr(ivrid)) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "Ivr id not found!\n");
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Ivr id not found!\n");
		goto end;
	}
	else
	{
		char* ivr_path = NULL;
		int tries = 10, fd = -1;

		ivr_path = switch_core_session_sprintf(session, "%s%s.lua", switch_core_get_variable("ivrlua_path"), ivrid);

		while (--tries && fd) {
			fd = access(ivr_path, F_OK);
		}

		if (fd) {
			int ok = 0;
			char* http_ivr_server = switch_core_get_variable("http_ivr_server");
			tries = 3;
			while (--tries)
			{
				const char* curl_response_code = NULL;
				switch_core_session_execute_application(session, "set", "curl_timeout=2");
				switch_core_session_execute_application(session, "curl", switch_core_session_sprintf(session, "%s post Modal_id=%s", http_ivr_server, ivrid));
				curl_response_code = switch_channel_get_variable(channel, "curl_response_code");
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "curl_response: %s\n", switch_channel_get_variable(channel, "curl_response_data"));
				if (curl_response_code && atoi(curl_response_code) == 200)
				{
					ok++;
					break;
				}
			}
			if (ok)
			{
				switch_core_session_execute_application(session, "lua", ivr_path);
			}
		}
		else
		{
			switch_core_session_execute_application(session, "lua", ivr_path);
		}
	}

end:
	return;
}

static void cr_bridge_process(switch_core_session_t* session, char* callnum, switch_bool_t outside, char* flowdata, char* callerid)
{
	switch_channel_t* channel = switch_core_session_get_channel(session);
	switch_caller_extension_t* extension = NULL;
	switch_caller_profile_t* caller_profile = NULL;
	const char* company_code = switch_channel_get_variable(channel, "company_code");
	char* ex_flowdata = NULL;
	switch_bool_t ivrchans_check = SWITCH_FALSE;

	if (!(caller_profile = switch_channel_get_caller_profile(channel))) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_ERROR, "Error Obtaining Profile!\n");
		goto end;
	}
	if ((extension = switch_caller_extension_new(session, "callinroute", caller_profile->destination_number)) == 0) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_CRIT, "Memory Error!\n");
		goto end;
	}

	if (outside) {
		callnum = (char*)cr_normalize_mobile_destination(session, callnum, company_code);
	}

	if (zstr(company_code) || !check_company_status(company_code)) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this call is not permitted! [%s]\n", callnum);
		switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
		switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(unlawful_callout, switch_core_session_get_pool(session)), NULL);
		goto end;
	}
	if (outside)
	{
		if (!check_sys_blacklist(callnum, 2, 1) || !check_blacklist(callnum, 2, 1, company_code)) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this call is not permitted! [%s]\n", callnum);
			switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
			switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(unlawful_callout, switch_core_session_get_pool(session)), NULL);
			goto end;
		}
		else if (enchans && !cr_check_ivrchans(1, company_code, switch_core_session_get_uuid(session)))
		{
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, calloutroute limit is reached! [%s]\n", company_code);
			switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
			switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(full_callout, switch_core_session_get_pool(session)), NULL);
			goto ob_end;
		}
		ivrchans_check = SWITCH_TRUE;
	}
	if (!flowdata || !strstr(flowdata, "b_calltype=")) {
		ex_flowdata = switch_mprintf("%s[b_calltype=%s]", flowdata ? flowdata : "", outside ? "3" : "1");
	}
	if (outside)
	{
		char* trunkid = NULL, * rpdst = NULL;
		const char* use_gateway = switch_channel_get_variable(channel, "use_gateway");
		if (zstr(use_gateway))
		{

			trunkid = cr_get_trunk(callnum, &rpdst, company_code);
		}
		else
		{
			cr_get_trunk_by_id(use_gateway, callnum, &rpdst, company_code);
		}
		if (!zstr(callerid))
			switch_channel_set_variable(channel, "cti_callid", callerid);
		bridgeapps(session, extension, zstr(rpdst) ? callnum : rpdst, callnum, ex_flowdata ? ex_flowdata : flowdata, "", SWITCH_TRUE,
			!zstr(use_gateway) ? use_gateway : (!zstr(trunkid) ? trunkid : ""), company_code);
		switch_safe_free(trunkid);
		switch_safe_free(rpdst);
	}
	else
	{
		bridgeapps(session, extension, callnum, NULL, ex_flowdata ? ex_flowdata : flowdata, "", SWITCH_FALSE, NULL, company_code);
	}

	exec_apps(session, extension);
	if (!outside)
	{
		switch_call_cause_t cause = switch_channel_str2cause(switch_channel_get_variable(channel, "originate_disposition"));
		int type = 0;
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "type [%s],cause[%d]\n", switch_channel_get_variable(channel, "originate_disposition"), cause);
		if (cause == SWITCH_CAUSE_NORMAL_CLEARING)
			type = 0;
		else if (cause == SWITCH_CAUSE_USER_BUSY)
			type = 1;
		else if (cause == SWITCH_CAUSE_USER_NOT_REGISTERED)
			type = 3;
		else if (cause == SWITCH_CAUSE_UNALLOCATED_NUMBER ||
			cause == SWITCH_CAUSE_NO_USER_RESPONSE ||
			cause == SWITCH_CAUSE_NO_ANSWER ||
			cause == SWITCH_CAUSE_SUBSCRIBER_ABSENT || 
			cause == SWITCH_CAUSE_DESTINATION_OUT_OF_ORDER ||
			cause == SWITCH_CAUSE_NORMAL_UNSPECIFIED || 
			cause == SWITCH_CAUSE_NORMAL_TEMPORARY_FAILURE ||
			cause == SWITCH_CAUSE_SERVICE_NOT_IMPLEMENTED ||
			cause == SWITCH_CAUSE_INCOMPATIBLE_DESTINATION ||
			cause == SWITCH_CAUSE_MANDATORY_IE_MISSING )
			type = 2;
		if (type)
		{
			cr_failtransfer_t failtransfer = { 0 };
			switch_bool_t t_outside = outside;
			outside = cr_check_ext_failtransfer(callnum, type, session, &failtransfer);
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "type [%d],transfercallee[%s]\n", type, failtransfer.callee);
			if (failtransfer.callee)
			{
				char* transfercallee = failtransfer.callee;
				const char* dial_transfercallee = transfercallee;
				if (enchans && t_outside && ivrchans_check) {
					cr_del_ivrchans(1, company_code, switch_core_session_get_uuid(session));
				}
				switch_caller_extension_add_application(session, extension, "hash", "insert/${domain_name}-last_dial_ext/${dialed_extension}/${uuid}");

				ivrchans_check = SWITCH_FALSE;
				if (outside)
				{
					dial_transfercallee = cr_normalize_mobile_destination(session, transfercallee, company_code);
					if (!check_sys_blacklist(dial_transfercallee, 2, 1) || !check_blacklist(dial_transfercallee, 2, 1, company_code)) {
						switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, this call is not permitted! [%s]\n", dial_transfercallee);
						switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
						switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(unlawful_callout, switch_core_session_get_pool(session)), NULL);
						switch_safe_free(transfercallee);
						switch_safe_free(failtransfer.use_gateway);
						switch_safe_free(failtransfer.gw_outbound_call_id);
						goto end;
					}
					else if (enchans && !cr_check_ivrchans(1, company_code, switch_core_session_get_uuid(session)))
					{
						switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Sorry, calloutroute limit is reached! [%s]\n", company_code);
						switch_ivr_sleep(session, 500, SWITCH_TRUE, NULL);
						switch_ivr_play_file(session, NULL, switch_core_get_variable_pdup(full_callout, switch_core_session_get_pool(session)), NULL);
						switch_safe_free(transfercallee);
						switch_safe_free(failtransfer.use_gateway);
						switch_safe_free(failtransfer.gw_outbound_call_id);
						goto ob_end;
					}
					ivrchans_check = SWITCH_TRUE;
				}
				extension = switch_caller_extension_new(session, "failedtransfer", dial_transfercallee);
				if (!extension) {
					switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_ERROR, "Unable to create failed-transfer extension for [%s]\n", dial_transfercallee);
					switch_safe_free(failtransfer.callee);
					switch_safe_free(failtransfer.use_gateway);
					switch_safe_free(failtransfer.gw_outbound_call_id);
					goto ob_end;
				}
				if (outside)
				{
					char* trunkid = NULL, * rpdst = NULL, *t = NULL;
					const char* use_gateway = switch_channel_get_variable(channel, "use_gateway");
					//switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "use_gateway [%s],use_gateway [%s],gw_outbound_call_id[%s]\n", use_gateway, failtransfer.use_gateway, failtransfer.gw_outbound_call_id);
					if (zstr(use_gateway))
					{
						use_gateway = failtransfer.use_gateway;
					}
					if (zstr(use_gateway))
					{

						trunkid = cr_get_trunk((char*)dial_transfercallee, &rpdst, company_code);
					}
					else
					{
						cr_get_trunk_by_id(use_gateway, (char*)dial_transfercallee, &rpdst, company_code);
					}
					if (!zstr(callerid))
						switch_channel_set_variable(channel, "cti_callid", callerid);
					else if(!switch_channel_get_variable(channel, "cti_callid") && !switch_channel_get_variable(channel, "gw_outbound_call_id"))
					{
						switch_channel_set_variable_safe(channel, "gw_outbound_call_id", failtransfer.gw_outbound_call_id);
					}
					t = zstr(rpdst) ? (char*)dial_transfercallee : rpdst;
					switch_channel_set_variable(channel, "ext_transferto", t);
					bridgeapps(session, extension, t, dial_transfercallee, ex_flowdata ? ex_flowdata : flowdata, "", SWITCH_TRUE,
						!zstr(use_gateway) ? use_gateway : (!zstr(trunkid) ? trunkid : ""), company_code);
					switch_safe_free(trunkid);
					switch_safe_free(rpdst);
					switch_safe_free(failtransfer.use_gateway);
					switch_safe_free(failtransfer.gw_outbound_call_id);
				}
				else
				{
					switch_channel_set_variable(channel, "ext_transferto", transfercallee);
					bridgeapps(session, extension, transfercallee, NULL, ex_flowdata ? ex_flowdata : flowdata, "", SWITCH_FALSE, NULL, company_code);
				}

				exec_apps(session, extension);
				switch_safe_free(failtransfer.callee);
			}
		}
	}

	if (0)
		cr_dispose_hangup(session, extension, SWITCH_FALSE);
ob_end:
	if (enchans && outside && ivrchans_check) {
		cr_del_ivrchans(1, company_code, switch_core_session_get_uuid(session));
	}
end:
	switch_safe_free(ex_flowdata);
	return;
}

#define CUS_BRIDGE_DESC "cus_bridge"
#define CUS_BRIDGE_USAGE "<callnum> <type> [flowdata] [callerid]"

SWITCH_STANDARD_APP(cus_bridge_function)
{
	char* argv[4] = { 0 };
	int argc = 0;
	char* mydata = NULL;
	char* callnum = NULL, * flowdata = NULL, * callerid = NULL;
	int type = 1;

	if (!zstr(data)) {
		mydata = switch_core_session_strdup(session, data);
		argc = switch_separate_string(mydata, ' ', argv, (sizeof(argv) / sizeof(argv[0])));
	}
	else {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "-USAGE: %s\n", CUS_BRIDGE_USAGE);
		goto end;
	}

	if (argc < 2)
	{
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "-USAGE: %s\n", CUS_BRIDGE_USAGE);
		goto end;
	}

	if (zstr(argv[0])) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "-USAGE: %s\n", CUS_BRIDGE_USAGE);
		goto end;
	}
	else
	{
		callnum = argv[0];
		type = switch_safe_atoi(argv[1], 1);
		switch (type)
		{
		case 1:
		case 2:
		default:
			cr_bridge_process(session, callnum, SWITCH_FALSE, argv[2], NULL);
			break;
		case 3:
		case 4:
		{
			if (argv[2] && !strchr(argv[2], '=')) {
				callerid = argv[2];
			}
			else
			{
				flowdata = argv[2];
				callerid = argv[3];
			}
			//switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_INFO, "callerid: %s\n", callerid ? callerid : "");
			cr_bridge_process(session, callnum, SWITCH_TRUE, flowdata, callerid);
			break;
		}
		}
	}

end:
	return;
}

#define CR_GETTRUNK_SYNTAX "<callnum> <company_code> [trunkid]"
SWITCH_STANDARD_API(cr_gettrunk_function)
{
	char* argv[3] = { 0 }, * mycmd = NULL, * trunkid = NULL, * rpdst = NULL;
	int argc = 0;

	if (zstr(cmd)) {
		goto done;
	}

	if (!(mycmd = strdup(cmd))) {
		goto done;
	}

	if ((argc = switch_separate_string(mycmd, ' ', argv, (sizeof(argv) / sizeof(argv[0])))) < 2) {
		goto done;
	}

	if (zstr(argv[2]))
	{
		trunkid = cr_get_trunk(argv[0], &rpdst, argv[1]);
	}
	else
	{
		cr_get_trunk_by_id(argv[2], argv[0], &rpdst, argv[1]);
	}

	if (!zstr(trunkid))
	{
		stream->write_function(stream, "%s %s", trunkid, rpdst ? rpdst : "");
	}
	else
	{
		if (!zstr(argv[1]))
		{
			stream->write_function(stream, "%s %s", argv[1], rpdst ? rpdst : "");
		}
	}

done:
	switch_safe_free(mycmd);
	switch_safe_free(trunkid);
	switch_safe_free(rpdst);
	return SWITCH_STATUS_SUCCESS;
}

#define MAKECALL_SYNTAX "<deviceid callnum calltype company_code afloatdata|bfloatdata> [callerid]"
SWITCH_STANDARD_API(makecall_function)
{
	char* mycmd = NULL, * para = NULL, * argv[6] = { 0 }, * f_argv[2] = { 0 }, * floatdata, * afloatdata, * bfloatdata, * callerid, * company_code = NULL;
	int argc = 0, type = 1;

	if (zstr(cmd)) {
		goto usage;
	}
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG, "cmd [%s]\n", cmd);
	if (!(mycmd = strdup(cmd))) {
		goto usage;
	}

	if ((argc = switch_separate_string(mycmd, ' ', argv, (sizeof(argv) / sizeof(argv[0])))) < 5) {
		goto usage;
	}
	else
	{
		floatdata = argv[4];
		switch_separate_string(floatdata, '|', f_argv, (sizeof(f_argv) / sizeof(f_argv[0])));
		afloatdata = f_argv[0];
		bfloatdata = f_argv[1];
	}

	callerid = argv[5];

	type = switch_safe_atoi(argv[2], 1);
	company_code = argv[3];
	if (type == 2 || type == 4)
	{
		char* trunk_id, * rpdst;
		trunk_id = rpdst = NULL;
		if (!zstr(afloatdata))
		{
			char* tmp = strdup(afloatdata);
			char* p = strstr(tmp, "use_gateway=");
			if (p) {
				char* p_end = NULL;
				p += 12;
				p_end = strchr(p, '&');
				if (p_end) {
					*p_end = '\0';
				}
				trunk_id = strdup(p);
			}
			switch_safe_free(tmp);
		}

		if (trunk_id)
			cr_get_trunk_by_id(trunk_id, argv[0], &rpdst, company_code);
		else
			trunk_id = cr_get_trunk(argv[0], &rpdst, company_code);
		if (!zstr(trunk_id)) {
			char* org_str = argv[0];
			if (!zstr(rpdst))
				org_str = rpdst;
			para = switch_mprintf("'{%signore_early_media=true,company_code=%s}%s[a_calltype=1,short_channel_name=%s]sofia/gateway/%s/%s' '&cus_bridge(%s %s %s %s)'",
				cr_aidenoise_bleg_prefix(), company_code, afloatdata ? afloatdata : "", argv[0], trunk_id, org_str, argv[1], argv[2], bfloatdata ? bfloatdata : "", callerid ? callerid : "");
			switch_api_execute("originate", para, NULL, stream);
		}
		else {
			stream->write_function(stream, "No trunk find\n");
		}
		switch_safe_free(trunk_id);
		switch_safe_free(rpdst);
	}
	else
	{
		para = switch_mprintf("'{%scompany_code=%s}%s[a_calltype=2,short_channel_name=%s]user/%s' '&cus_bridge(%s %s %s %s)'",
			cr_aidenoise_bleg_prefix(), company_code, afloatdata ? afloatdata : "", argv[0], argv[0], argv[1], argv[2], bfloatdata ? bfloatdata : "", callerid ? callerid : "");
		switch_api_execute("originate", para, NULL, stream);
	}
	goto done;

usage:
	stream->write_function(stream, "-USAGE: %s\n", MAKECALL_SYNTAX);

done:
	switch_safe_free(mycmd);
	switch_safe_free(para);
	return SWITCH_STATUS_SUCCESS;
}

#define CR_GETobdial_string_SYNTAX "destcallnum|company_code|trunkid|callerid"
SWITCH_STANDARD_API(cr_getobdial_string_function)
{
	char* argv[4] = { 0 }, * mycmd, * dest_num, * company_code, * trunkid, * callerid, * rpdst;
	int argc = 0;
	mycmd = dest_num = company_code = trunkid = callerid = rpdst = NULL;

	if (zstr(cmd)) {
		goto done;
	}

	if (!(mycmd = strdup(cmd))) {
		goto done;
	}

	if ((argc = switch_separate_string(mycmd, '|', argv, (sizeof(argv) / sizeof(argv[0])))) < 2) {
		goto done;
	}

	dest_num = argv[0];
	company_code = argv[1];
	callerid = argv[3];

	if (zstr(argv[2]))
	{
		trunkid = cr_get_trunk(dest_num, &rpdst, company_code);
	}
	else
	{
		cr_get_trunk_by_id(argv[2], dest_num, &rpdst, company_code);
	}

	if (!zstr(trunkid))
	{
		if (zstr(callerid))
		{
			stream->write_function(stream, "sofia/gateway/%s/%s",
				trunkid, rpdst ? rpdst : "");
		}
		else
		{
			stream->write_function(stream, "[callerid=%s,origination_caller_id_name=%s,origination_caller_id_number=%s]sofia/gateway/%s/%s",
				callerid, callerid, callerid, trunkid, rpdst ? rpdst : "");
		}
	}
	else if (!zstr(argv[2]))
	{
		if (zstr(callerid))
		{
			stream->write_function(stream, "sofia/gateway/%s/%s",
				argv[2], argv[0]);
		}
		else
		{
			stream->write_function(stream, "[callerid=%s,origination_caller_id_name=%s,origination_caller_id_number=%s]sofia/gateway/%s/%s",
				callerid, callerid, callerid, argv[2], argv[0]);
		}
	}

done:
	switch_safe_free(mycmd);
	switch_safe_free(trunkid);
	switch_safe_free(rpdst);
	return SWITCH_STATUS_SUCCESS;
}

#define CR_ext_xml_flush_SYNTAX "<users>"
SWITCH_STANDARD_API(cr_ext_xml_flush_function)
{
	char* mycmd = NULL, * argv[300] = { 0 }, * dup_domain = NULL;
	int argc = 0;
	int r = 0, tr = 0;
	//switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING, "%s\n", cmd);
	if (!zstr(cmd) && (mycmd = strdup(cmd))) {
		argc = switch_split(mycmd, ',', argv);
	}

	if (argc > 0) {
		dup_domain = switch_core_get_domain(SWITCH_TRUE);
		for (size_t i = 0; i < argc; i++)
		{
			char* user = argv[i], * domain = NULL;
			if ((domain = strchr(user, '@'))) {
				*domain++ = '\0';
			}
			else {
				domain = dup_domain;
			}
			//switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING, "user [%s@%s]\n", user, domain);
			if (!domain) {
				continue;
			}
			tr = switch_xml_clear_user_cache("id", user, domain);
			r += tr;
		}
	}

	stream->write_function(stream, "+OK cleared %u entr%s\n", r, r == 1 ? "y" : "ies");

	switch_safe_free(mycmd);
	switch_safe_free(dup_domain);
	return SWITCH_STATUS_SUCCESS;
}

static void cr_set_obcall_vars(switch_channel_t* channel, switch_event_t* ovars, switch_event_t* event, const char* floatdata)
{
	if (!zstr(floatdata))
	{
		if (channel)
		{
			char* paras[50] = { 0 };
			int i = 0, argc = 0;
			argc = switch_separate_string((char*)floatdata, '*', paras, (sizeof(paras) / sizeof(paras[0])));
			for (; i < argc; i++)
			{
				char* var = paras[i];
				if (!zstr(var))
				{
					/* 返回值归通道所有，不能 free */
					const char *val = switch_channel_get_variable_dup(channel, var, SWITCH_FALSE, -1);
					if (!zstr(val))
					{
						switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, var, val);
					}
				}
			}
		}
		else if (ovars)
		{
			char* paras[50] = { 0 };
			int i = 0, argc = 0;
			argc = switch_separate_string((char*)floatdata, '*', paras, (sizeof(paras) / sizeof(paras[0])));
			for (; i < argc; i++)
			{
				char* var = paras[i];
				if (!zstr(var))
				{
					const char* val = switch_event_get_header(ovars, var);
					if (!zstr(val))
					{
						switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, var, val);
					}
				}
			}
		}
	}
}

static switch_status_t cr_ob_hangup(switch_core_session_t* session)
{
	switch_channel_t* channel = switch_core_session_get_channel(session);
	const char* gotoextention = switch_channel_get_variable(channel, "obc_gotoextention");
	if (!zstr(gotoextention))
	{
		switch_event_t* event;
		const char* company_code = switch_channel_get_variable(channel, "company_code");
		if (!strcmp("agentcall", gotoextention) || !strcmp("ycagentcall", gotoextention))
		{
			if (switch_event_create_subclass(&event, SWITCH_EVENT_CUSTOM, OBCALL_EVENT) == SWITCH_STATUS_SUCCESS) {
				const char* cc_queue_answered_epoch = NULL;
				const char* cc_agent = switch_channel_get_variable(channel, "cc_agent");
				switch_bool_t isok = SWITCH_FALSE;
				if (!zstr(cc_agent))
				{
					isok = SWITCH_TRUE;
					cc_queue_answered_epoch = switch_channel_get_variable(channel, "cc_queue_answered_epoch");
				}
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_e_type", "3");
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "company_code", company_code);
				cr_set_obcall_vars(channel, NULL, event, switch_channel_get_variable(channel, "obc_return_floatdata"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callfrom", switch_channel_get_variable(channel, "obc_callfrom"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callfrom_stime", switch_channel_get_variable(channel, "obc_callfrom_stime"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_status", isok ? "9" : "99");
				if (isok) {
					switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callto_stime", cc_queue_answered_epoch);
				}
				else
					switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_calltofailcode", switch_channel_get_variable(channel, "cc_queue_originate_cause"));
				switch_event_fire(&event);
			}
		}
		else if (!strcmp("voicecall", gotoextention) || !strcmp("tocontext", gotoextention) || !strcmp("robotcall", gotoextention) || !strcmp("ttscall", gotoextention)|| !strcmp("mcall", gotoextention))
		{
			if (switch_event_create_subclass(&event, SWITCH_EVENT_CUSTOM, OBCALL_EVENT) == SWITCH_STATUS_SUCCESS) {
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_e_type", "3");
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "company_code", company_code);
				cr_set_obcall_vars(channel, NULL, event, switch_channel_get_variable(channel, "obc_return_floatdata"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callfrom", switch_channel_get_variable(channel, "obc_callfrom"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callfrom_stime", switch_channel_get_variable(channel, "obc_callfrom_stime"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_status", "9");
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_presskey", switch_channel_get_variable(channel, "obc_presskey"));
				switch_event_fire(&event);
			}
		}
		else if (!strcmp("bookingcall", gotoextention))
		{
			if (switch_event_create_subclass(&event, SWITCH_EVENT_CUSTOM, OBCALL_EVENT) == SWITCH_STATUS_SUCCESS) {
				switch_bool_t isok = SWITCH_FALSE;
				const char* originate_failed_cause = switch_channel_get_variable(channel, "originate_failed_cause");
				if (zstr(originate_failed_cause))
				{
					isok = SWITCH_TRUE;
				}
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_e_type", "3");
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "company_code", company_code);
				cr_set_obcall_vars(channel, NULL, event, switch_channel_get_variable(channel, "obc_return_floatdata"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callfrom", switch_channel_get_variable(channel, "obc_callfrom"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callfrom_stime", switch_channel_get_variable(channel, "obc_callfrom_stime"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_status", isok ? "9" : "99");
				if (isok) {
					switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callto_stime", switch_channel_get_variable(channel, "first_bridge_on"));
				}
				else
					switch_event_add_header(event, SWITCH_STACK_BOTTOM, "obc_calltofailcode", "%d", switch_channel_str2cause(originate_failed_cause));
				switch_event_fire(&event);
			}
		}
	}
	return SWITCH_STATUS_SUCCESS;
}

#define cr_ob_hangup_handlers_SYNTAX "no para"
SWITCH_STANDARD_API(cr_ob_hangup_handlers_function)
{
	if (session) {
		cr_ob_hangup(session);
		switch_core_session_rwunlock(session);
	}
	return SWITCH_STATUS_SUCCESS;
}

switch_state_handler_table_t cr_ob_state_handlers = {
	/*.on_init */ NULL,
	/*.on_routing */ NULL,
	/*.on_execute */ NULL,
	/*.on_hangup */ NULL,
	/*.on_exchange_media */ NULL,
	/*.on_soft_execute */ NULL,
	/*.on_consume_media */ NULL,
	/*.on_hibernate */ NULL,
	/*.on_reset */ NULL,
	/*.on_park */ NULL,
	/*.on_reporting */ cr_ob_hangup,
	/*.on_destroy */ NULL
};

#define OB_MAKECALL_SYNTAX "<callfrom|company_code|gotoextention|callerid|timeout> [floatdata]"
SWITCH_STANDARD_API(ob_makecall_function)
{
	char* mycmd = NULL, * argv[5] = { 0 }, * callfrom, * company_code, * gotoextention, * callerid, * timeout, * floatdata, * org_str = NULL;
	int argc = 0, fail = 0;
	switch_core_session_t* new_session = NULL;
	switch_call_cause_t cause = SWITCH_CAUSE_NORMAL_CLEARING;
	switch_status_t status = SWITCH_STATUS_FALSE;
	switch_event_t* ovars = NULL;

	if (zstr(cmd)) {
		goto usage;
	}

	if ((floatdata = strchr(cmd, ' ')))
	{
		switch_size_t len = floatdata - cmd;
		mycmd = (char*)malloc((len + 1) * sizeof(char));
		if (!mycmd)
		{
			goto usage;
		}
		else
		{
			strncpy(mycmd, cmd, len);
			mycmd[len] = '\0';
			floatdata++;
			*floatdata++ = '\0';
			floatdata[strlen(floatdata) - 1] = '\0';
		}
	}
	else
	{
		goto usage;
	}

	if ((argc = switch_separate_string(mycmd, '|', argv, (sizeof(argv) / sizeof(argv[0])))) < 3) {
		goto usage;
	}
	else
	{
		callfrom = argv[0];
		company_code = argv[1];
		gotoextention = argv[2];
		callerid = argv[3];
		timeout = zstr(argv[4]) ? "60" : argv[4];
	}

	if (zstr(callfrom) || zstr(company_code) || zstr(gotoextention))
	{
		goto usage;
	}
	else
	{
	   switch_bool_t if_ext = cr_check_if_ext(callfrom, company_code);
    if (!if_ext)
    {
		char* trunkid, * rpdst, * sip_from, * usrphone_str, * destination;
		trunkid = rpdst = sip_from = usrphone_str = destination = NULL;
		trunkid = cr_get_trunk(callfrom, &rpdst, company_code);
		if (!zstr(rpdst)) {
			destination = rpdst;
		}
		else {
			destination = callfrom;
		}
		if (!trunkid)
		{
			switch_event_t* event;
			switch_safe_free(rpdst);
			//???????????????·??????????????????????????
			if (switch_event_create(&ovars, SWITCH_EVENT_REQUEST_PARAMS) == SWITCH_STATUS_SUCCESS)
			{
				char* paras[50] = { 0 };
				int i = 0;
				argc = switch_separate_string(floatdata, '&', paras, (sizeof(paras) / sizeof(paras[0])));
				for (; i < argc; i++)
				{
					char* tmp[2] = { 0 };
					if (paras[i] && switch_separate_string(paras[i], '=', tmp, (sizeof(tmp) / sizeof(tmp[0]))) == 2)
					{
						if (!zstr(tmp[0]) && !zstr(tmp[1]))
						{
							switch_event_add_header(ovars, SWITCH_STACK_BOTTOM, tmp[0], tmp[1]);
						}
					}
				}
			}
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "Originate Failed.  Cause: %s\n", "not found trunkid,please check callout route");
			if (switch_event_create_subclass(&event, SWITCH_EVENT_CUSTOM, OBCALL_EVENT) == SWITCH_STATUS_SUCCESS) {
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_e_type", "1");
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "company_code", company_code);
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callfrom", callfrom);
				cr_set_obcall_vars(NULL, ovars, event, switch_event_get_header(ovars, "obc_return_floatdata"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callstatus", "0");
				switch_event_add_header(event, SWITCH_STACK_BOTTOM, "obc_callfailcode", "%d", 991);
				switch_event_fire(&event);
			}
			goto usage;
		}
		else
		{
			char tmp[8] = "";
			strncpy(tmp, argv[0], 7);
			usrphone_str = switch_mprintf(",usrphone=%s,usrphone_prefix=%s", callfrom, tmp);
		}
		if (!zstr(callerid))
		{
			sip_from = switch_mprintf(",origination_caller_id_number=%s", callerid);

		}
		org_str = switch_mprintf("{%signore_early_media=true,originate_timeout=%s,company_code=%s,obc_gotoextention=%s%s}"
        			"[a_calltype=1,real_caller=%s,short_channel_name=%s,obc_callfrom=%s%s]sofia/gateway/%s/%s",
        			cr_aidenoise_bleg_prefix(), timeout, company_code, gotoextention, sip_from ? sip_from : "",
        			callfrom, callfrom, callfrom, usrphone_str ? usrphone_str : "", trunkid, destination);

        switch_safe_free(trunkid);
        switch_safe_free(rpdst);
        switch_safe_free(sip_from);
        switch_safe_free(usrphone_str);
    }else{
    org_str = switch_mprintf("{%signore_early_media=true,originate_timeout=%s,company_code=%s,obc_gotoextention=%s%s}"
                "[a_calltype=1,real_caller=%s,short_channel_name=%s,obc_callfrom=%s%s]user/%s%s",
                cr_aidenoise_bleg_prefix(), timeout, company_code, gotoextention,  "",
                callfrom, callfrom, callfrom,  "", company_code,callfrom);
    }


		if (switch_event_create(&ovars, SWITCH_EVENT_REQUEST_PARAMS) == SWITCH_STATUS_SUCCESS)
		{
			char* paras[50] = { 0 };
			int i = 0;
			argc = switch_separate_string(floatdata, '&', paras, (sizeof(paras) / sizeof(paras[0])));
			for (; i < argc; i++)
			{
				char* tmp[2] = { 0 };
				if (paras[i] && switch_separate_string(paras[i], '=', tmp, (sizeof(tmp) / sizeof(tmp[0]))) == 2)
				{
					if (!zstr(tmp[0]) && !zstr(tmp[1]))
					{
						switch_event_add_header(ovars, SWITCH_STACK_BOTTOM, tmp[0], tmp[1]);
					}
				}
			}
		}


		floatdata = argv[1];

		if ((status =
			switch_ivr_originate(NULL, &new_session, &cause, org_str, 0, NULL, NULL, NULL, NULL, ovars, SOF_NONE, NULL)) != SWITCH_STATUS_SUCCESS) {
			fail = 1;
		}

		if (fail || !new_session) {
			const char* fail_str = switch_channel_cause2str(cause);
			switch_event_t* event;
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO, "Originate Failed.  Cause: %s\n", fail_str);
			if (switch_event_create_subclass(&event, SWITCH_EVENT_CUSTOM, OBCALL_EVENT) == SWITCH_STATUS_SUCCESS) {
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_e_type", "1");
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "company_code", company_code);
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callfrom", callfrom);
				cr_set_obcall_vars(NULL, ovars, event, switch_event_get_header(ovars, "obc_return_floatdata"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callstatus", "0");
				switch_event_add_header(event, SWITCH_STACK_BOTTOM, "obc_callfailcode", "%d", cause);
				switch_event_fire(&event);
			}
			goto usage;
		}
		else {
			switch_channel_t* channel = switch_core_session_get_channel(new_session);
			switch_event_t* event;
			switch_channel_set_variable_printf(channel, "obc_callfrom_stime", "%" SWITCH_TIME_T_FMT, switch_micro_time_now() / 1000000);
			if (switch_event_create_subclass(&event, SWITCH_EVENT_CUSTOM, OBCALL_EVENT) == SWITCH_STATUS_SUCCESS) {
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_e_type", "1");
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "company_code", company_code);
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callfrom", callfrom);
				cr_set_obcall_vars(NULL, ovars, event, switch_event_get_header(ovars, "obc_return_floatdata"));
				switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "obc_callstatus", "1");
				switch_event_fire(&event);
			}
			switch_channel_set_variable_safe(channel, SWITCH_SESSION_IN_HANGUP_HOOK_VARIABLE, "true");
			switch_channel_set_variable_safe(channel, SWITCH_API_REPORTING_HOOK_VARIABLE, "cr_ob_hangup_handlers");
			switch_ivr_session_transfer(new_session, callfrom, "XML", gotoextention);
			/* switch_ivr_originate 返回的会话带读锁，必须释放，否则会话及其内存池永远无法销毁 */
			switch_core_session_rwunlock(new_session);
		}
	}

	goto done;

usage:
	stream->write_function(stream, "-USAGE: %s\n", OB_MAKECALL_SYNTAX);

done:
	switch_safe_free(mycmd);
	switch_safe_free(org_str);
	switch_event_destroy(&ovars);
	return SWITCH_STATUS_SUCCESS;
}

#define CALLINOUT_DESC "callinoutroute"
#define CALLINOUT_USAGE "destination_number"

SWITCH_STANDARD_APP(callinoutroute_function)
{
	char* mydata = NULL;
	char* argv[2] = { 0 };
	char* dest_num = NULL;
	hiredis_resp_t resps_1 = { 0 };
	char* cmd = NULL;
	int match = 0;
	switch_channel_t* channel = switch_core_session_get_channel(session);
	const char* channel_name = switch_channel_get_variable(channel, "channel_name");
	const char* company_code = switch_channel_get_variable(channel, "company_code");
	const char* caller_id_number = switch_channel_get_variable(channel, "caller_id_number");
	const char* effective_caller_id_number = switch_channel_get_variable(channel, "effective_caller_id_number");

	if (!zstr(data)) {
		mydata = switch_core_session_strdup(session, data);
		switch_separate_string(mydata, ' ', argv, (sizeof(argv) / sizeof(argv[0])));
	}
	else {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "No Destination number provided\n");
		return;
	}

	if (!argv[0]) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "Route not found!\n");
		return;
	}
	dest_num = argv[0];

	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
		"[callinoutroute-entry] data=%s dest_num=%s channel_name=%s caller_id_number=%s effective_caller_id_number=%s\n",
		zstr(data) ? "" : data,
		zstr(dest_num) ? "" : dest_num,
		zstr(channel_name) ? "" : channel_name,
		zstr(caller_id_number) ? "" : caller_id_number,
		zstr(effective_caller_id_number) ? "" : effective_caller_id_number);

	// Inbound calls normally do not provide company_code; resolve it from the
	// unique tenant-scoped callin route before deciding this is an outbound call.
	if (zstr(company_code)) {
		company_code = cr_get_callin_company_code(session, dest_num);
		if (!zstr(company_code)) {
			switch_channel_set_variable(channel, "company_code", company_code);
		}
	}

	// Check if the tenant-scoped callinroute matches.
	if (!zstr(company_code)) {
		cmd = switch_mprintf("default hmget callin_%q_%q callinrouteid timeid excutime proirety createmode routerline routername optextra "
			"match_callergroup match_callerid match_callerlen match_callednum match_calledlen replace_callerid replace_calledtrim "
			"replace_calledappend extracalledlen ifread_extracalled readvoice moh process_mode process_defined callbackurl company_code",
			company_code, dest_num);
		raw_api(cmd, NULL, NULL, &resps_1);
		switch_safe_free(cmd);
	}
	else {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
			"Company code is required to find callin route [%s]\n", dest_num);
	}

	if (resps_1.resp && resps_1.count == 24)
	{
		// Check if process_mode is valid/set (index 20)
		// If the key does not exist, Redis returns nil for all fields. 
		// We check callinrouteid (index 0) or process_mode (index 20) to ensure we have a valid route.
		if (resps_1.resp[0] != NULL)
		{
			match = 1;
		}
	}
	free_resps(&resps_1);

	if (match)
	{
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_INFO, "CallinRoute matched for %s, executing callinroute logic\n", dest_num);
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "[callinoutroute-route] dest_num=%s route=callinroute\n", dest_num);
		// Call callinroute_function with only the destination number
		callinroute_function(session, dest_num);
	}
	else
	{
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_INFO, "CallinRoute not matched for %s, executing extcalloutroute logic\n", dest_num);
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING, "[callinoutroute-route] dest_num=%s route=extcalloutroute\n", dest_num);
		// Call extcalloutroute_function with original data
		extcalloutroute_function(session, data);
	}
}

#define cr_hiredis_cmd_SYNTAX "cmd"
SWITCH_STANDARD_API(cr_hiredis_cmd_function)
{
	if (!zstr(cmd)) {
		raw_api(cmd, NULL, NULL, NULL);
	}

	return SWITCH_STATUS_SUCCESS;
}
int  check_date_time()
{
	//struct tm* Time;
	//time_t				Timet;
	//char				TimeStr[1024];	/* ??????? */
	//time(&Timet);
	//Time = localtime(&Timet);
	//sprintf(TimeStr, "%04d-%02d-%02d", Time->tm_year + 1900, Time->tm_mon + 1, Time->tm_mday);//, Time->tm_hour, Time->tm_min, Time->tm_sec, Timeb.millitm, index);
	//if (strcmp(TimeStr, "2021-12-31") >= 0) return -1;
	//if (Time->tm_year + 1900 > 2021) return -2;

	//time_t				Timet;
	//time(&Timet);
	//if (Timet >= 1682908682) return -1;

	return 2;
}
switch_application_interface_t* app_interface = NULL;

SWITCH_MODULE_LOAD_FUNCTION(mod_callinroute_dtb_load)
{
	switch_api_interface_t* api_interface;
	switch_status_t status;

	if (check_date_time() < 0)
	{
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "init license fail\n");
		return SWITCH_STATUS_TERM;
	}


	if (switch_event_reserve_subclass(OBCALL_EVENT) != SWITCH_STATUS_SUCCESS) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "Couldn't register subclass %s!\n", OBCALL_EVENT);
		return SWITCH_STATUS_TERM;
	}


	globals.pool = pool;

	switch_mutex_init(&globals.mutex, SWITCH_MUTEX_NESTED, globals.pool);

	strcpy(global_sn, switch_core_get_switchname());
	globals.sofia_dsn = switch_core_get_variable_pdup("runtime_odbc_dsn", pool);
	globals.ob_sip_port = switch_core_get_variable_pdup("outbound_sip_port", pool);

	if (cus_hiredis_load(pool, global_cf) != SWITCH_STATUS_SUCCESS) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "Couldn't load redis module for mod_callinroute_dtb!\n");
		mod_callinroute_dtb_shutdown();
		return SWITCH_STATUS_TERM;
	}

	if ((status = load_config()) != SWITCH_STATUS_SUCCESS) {
		mod_callinroute_dtb_shutdown();
		return SWITCH_STATUS_GENERR;
	}
	else
	{
		switch_stream_handle_t stream = { 0 };
		SWITCH_STANDARD_STREAM(stream);
		switch_api_execute("luarun", "respan_db.lua callinroute", NULL, &stream);
		switch_safe_free(stream.data);
	}

	*module_interface = switch_loadable_module_create_module_interface(pool, modname);

	SWITCH_ADD_APP(app_interface, "callinroute", "Callinroute", CR_DESC, callinroute_function, CR_USAGE, SAF_SUPPORT_NOMEDIA);
	SWITCH_ADD_APP(app_interface, "calloutroute", "Calloutroute", COR_DESC, calloutroute_function, COR_USAGE, SAF_SUPPORT_NOMEDIA);
	SWITCH_ADD_APP(app_interface, "c_deflect", "c_deflect", CD_DESC, c_deflect_function, CD_USAGE, SAF_NONE);

	SWITCH_ADD_APP(app_interface, "transferivr", "Transferivr", TRANSFERIVR_DESC, transferivr_function, TRANSFERIVR_USAGE, SAF_NONE);
	SWITCH_ADD_APP(app_interface, "cus_bridge", "Cus_bridge", CUS_BRIDGE_DESC, cus_bridge_function, CUS_BRIDGE_USAGE, SAF_SUPPORT_NOMEDIA);
	SWITCH_ADD_APP(app_interface, "extcalloutroute", "ExtCalloutroute", EXTCOR_DESC, extcalloutroute_function, COR_USAGE, SAF_SUPPORT_NOMEDIA);
	SWITCH_ADD_APP(app_interface, "callinoutroute", "CallinOutRoute", CALLINOUT_DESC, callinoutroute_function, CALLINOUT_USAGE, SAF_SUPPORT_NOMEDIA);

	SWITCH_ADD_API(api_interface, "cr_gettrunk", "get trunk id and replaced callnum", cr_gettrunk_function, CR_GETTRUNK_SYNTAX);
	SWITCH_ADD_API(api_interface, "makecall", "Makecall", makecall_function, MAKECALL_SYNTAX);
	SWITCH_ADD_API(api_interface, "ob_makecall", "ob_makecall", ob_makecall_function, OB_MAKECALL_SYNTAX);
	SWITCH_ADD_API(api_interface, "cr_ob_hangup_handlers", "obcall_hangup_handlers", cr_ob_hangup_handlers_function, cr_ob_hangup_handlers_SYNTAX);
	SWITCH_ADD_API(api_interface, "cr_hiredis_cmd", "cr_hiredis_cmd", cr_hiredis_cmd_function, cr_hiredis_cmd_SYNTAX);
	SWITCH_ADD_API(api_interface, "cr_getobdial_string", "get ob-dial-string", cr_getobdial_string_function, CR_GETobdial_string_SYNTAX);
	SWITCH_ADD_API(api_interface, "cr_ext_xml_flush", "flush ext xml cache", cr_ext_xml_flush_function, CR_ext_xml_flush_SYNTAX);

	return SWITCH_STATUS_SUCCESS;
}

SWITCH_MODULE_SHUTDOWN_FUNCTION(mod_callinroute_dtb_shutdown)
{
	switch_event_free_subclass(OBCALL_EVENT);
	switch_mutex_lock(globals.mutex);
	switch_safe_free(globals.app_odbc_dsn);
	switch_safe_free(globals.cpn_db_prefix);
	switch_mutex_unlock(globals.mutex);

	cus_hiredis_shutdown();

	return SWITCH_STATUS_SUCCESS;
}

/* For Emacs:
* Local Variables:
* mode:c
* indent-tabs-mode:t
* tab-width:4
* c-basic-offset:4
* End:
* For VIM:
* vim:set softtabstop=4 shiftwidth=4 tabstop=4 noet
*/
