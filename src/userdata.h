/*
 * Copyright (c) 2013, 2014 Jan-Piet Mens <jp@mens.de>
 * Copyright (c) 2026 Mikro Y <yc_8301jp@yahoo.co.jp>
 *
 * All rights reserved.
 * 
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 * 
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of mosquitto nor the names of its
 *    contributors may be used to endorse or promote products derived from
 *    this software without specific prior written permission.
 * 
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
#ifndef USERDATA_H
#define USERDATA_H

#include <stdbool.h>
#include <time.h>
#include "backends.h"
#include "cache.h"


struct cliententry {
	void *key;
	char *username;
	char *clientid;         /* Actual MQTT Client ID */
	char *backend_name;     /* Authentication backend */
	struct client_gc *gc;   /* MQTT Client GC */
	bool authenticated_once;/* Whether this entry has ever authenticated successfully */

	UT_hash_handle hh;
};

struct userdata {
	struct backend_p **be_list;
	char *superusers;		/* Static glob list */
	int fallback_be;		/* Backend to use for anonymous connections */
	char *anonusername;		/* Configured name of anonymous MQTT user */
	time_t acl_cacheseconds;		/* number of seconds to cache ACL lookups */
	time_t acl_cachejitter;		/* number of seconds to add/remove to cache ACL lookups TTL */
	struct cacheentry *aclcache;
	time_t auth_cacheseconds;		/* number of seconds to cache AUTH lookups */
	time_t auth_cachejitter;		/* number of seconds to add/remove to cache AUTH lookups TTL */
	struct cacheentry *authcache;
	struct cliententry *clients;
	// int log_quiet;
	int acl_deny_special_chars; /* Enable checking username and client ID for special characters (+, #, /). Default: 1 (1: enabled, 0: disabled) */
	struct client_gc_manager* gc_mgr; /* MQTT Client GC manager */
	struct backend_p *acl_backend;    /* ACL backend (`match` or a configured backend name, e.g., `files`, `http`). `match` uses the authentication backend */
};


void cliententry_remove(struct userdata *ud, struct cliententry *e);

#endif
