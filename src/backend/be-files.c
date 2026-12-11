/*
 * Copyright (c) 2017, Diehl Connectivity Solutions GmbH. 
 * Copyright (c) 2026 Mikro Y <yc_8301jp@yahoo.co.jp>
 * 
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 * this list of conditions and the following disclaimer. 2. Redistributions
 * in binary form must reproduce the above copyright notice, this list of
 * conditions and the following disclaimer in the documentation and/or other
 * materials provided with the distribution. 3. Neither the name of mosquitto
 * nor the names of its contributors may be used to endorse or promote
 * products derived from this software without specific prior written
 * permission.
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

#ifdef BE_FILES

#include <stdlib.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <fnmatch.h>
#include <mosquitto.h>
#include <mosquitto_broker.h>
#include <mosquitto_plugin.h>
#include "log.h"
#include "hash.h"
#include "backends.h"
#include "be-files.h"



typedef struct dllist_entry {
	struct dllist_entry *next;
	struct dllist_entry *prev;
} dllist_entry;

typedef struct dllist {
	dllist_entry head;
} dllist;

static inline void dllist_entry_init(dllist_entry * thiz)
{
	thiz->next = thiz->prev = thiz;
}

static inline void dllist_init(dllist * thiz)
{
	dllist_entry_init(&thiz->head);
}

static inline void dllist_entry_remove(dllist_entry * thiz)
{
	thiz->next->prev = thiz->prev;
	thiz->prev->next = thiz->next;
	dllist_entry_init(thiz);
}

static inline void dllist_entry_insert(dllist_entry * thiz, dllist_entry * other)
{
	dllist_entry *tmpPrev = thiz;
	dllist_entry *tmpNext = thiz->next;
	dllist_entry_remove(other);
	tmpNext->prev = other;
	other->next = tmpNext;
	other->prev = tmpPrev;
	tmpPrev->next = other;
}

static inline void dllist_push_back(dllist * thiz, dllist_entry * entry)
{
	dllist_entry_insert(thiz->head.prev, entry);
}

static inline bool dllist_empty(const dllist * thiz)
{
	return (thiz->head.next == &thiz->head);
}

/* intrusive doubly linked circular list (container_of) */
#if !(defined(offsetof))
#if defined(__GNUC__) && __GNUC__ >= 4
#define offsetof(type, member) __builtin_offsetof(type, member)
#else
#define offsetof(type, member) ((size_t)&((type*)NULL)->member)
#endif
#endif

/* Recover the containing structure from an embedded list node. */
#define dllist_entry_element(ptr, type, member) \
   (type*)((char*)(void*)ptr - offsetof(type, member))

#define dllist_for_each_element(thiz, iter, member) \
   for((iter) = dllist_entry_element((thiz)->head.next, typeof(*(iter)), member); \
       &(iter)->member != &(thiz)->head; \
       (iter) = dllist_entry_element((iter)->member.next, typeof(*(iter)), member))

typedef struct acl_entry {
	/* Link(ACL) node in a user's or global ACL list. */
	dllist_entry entry;
	int access;
	char *topic;
} acl_entry;

typedef struct pwd_entry {
	/* Link(Users) node in be_files.passwords list. */
	dllist_entry entry;
	char *username;
	char *password;
	/* List(acl_entry) of ACL objects for this user. */
	dllist acl_entries;
} pwd_entry;

typedef struct be_files {
	/* List of pwd_entry objects. */
	dllist passwords;
	bool acl_checks;
} be_files;


static dllist acl_entries = {{&acl_entries.head, &acl_entries.head}};

/*
 * ACL and password data structures.
 *
 * Example ACL file:
 *
 *   user alice
 *   topic readwrite /alice/#
 *   topic read /public/#
 *   topic write /server/command
 *
 *   user bob
 *   topic read /bob/#
 *
 *   pattern read /shared/#
 *
 * Memory structure:
 *
 * be_files *conf
 *   |
 *   +-- passwords
 *         |
 *         +-- pwd_entry (alice)
 *         |     |
 *         |     +-- username = "alice"
 *         |     +-- password = "$7$..."
 *         |     +-- acl_entries
 *         |           |
 *         |           +-- acl_entry
 *         |           |     access = READ | WRITE
 *         |           |     topic = "/alice/#"
 *         |           |
 *         |           +-- acl_entry
 *         |           |     access = READ
 *         |           |     topic = "/public/#"
 *         |           |
 *         |           +-- acl_entry
 *         |                 access = WRITE
 *         |                 topic = "/server/command"
 *         |
 *         +-- pwd_entry (bob)
 *         |     |
 *         |     +-- username = "bob"
 *         |     +-- password = "$7$..."
 *         |     +-- acl_entries
 *         |           |
 *         |           +-- acl_entry
 *         |                 access = READ
 *         |                 topic = "/bob/#"
 *
 * static dllist acl_entries
 *   |
 *   +-- acl_entry
 *         access = READ
 *         topic = "/shared/#"
 *
 * Each user can have multiple ACL entries.
 * Pattern ACL entries are shared by all users.
 */


static pwd_entry *find_pwd(be_files * conf, const char *username)
{
	pwd_entry *iter;

	dllist_for_each_element(&conf->passwords, iter, entry) {
		if (strcmp(username, iter->username) == 0)
			return iter;
	}
	return NULL;
}

/*
 * Parse the password file and create pwd_entry objects.
 *
 * be_files *conf
 *   |
 *   +-- passwords
 *         |
 *         +-- pwd_entry (alice)
 *         |     |
 *         |     +-- username = "alice"
 *         |     +-- password = "$7$..."
 *         |     +-- acl_entries = empty list
 *         |
 *         +-- pwd_entry (bob)
 *         |     |
 *         |     +-- username = "bob"
 *         |     +-- password = "$7$..."
 *         |     +-- acl_entries = empty list
 *
 * ACL entries are added later by read_acl().
 */
static bool read_passwords(be_files * conf, FILE * file)
{
	char line[512];
	char *pos;
	char *username;
	char *password;
	pwd_entry *entry;

	while (fgets(line, sizeof(line), file) != NULL) {
		if (line[0] == '#' || line[0] == '\r' || line[0] == '\n')
			continue;
		pos = strchr(line, ':');
		if (pos) {
			*pos = '\0';
			++pos;
			username = line;
			password = pos;
			pos = strchr(password, '\r');
			if (pos != NULL)
				*pos = '\0';
			pos = strchr(password, '\n');
			if (pos != NULL)
				*pos = '\0';
			entry = (pwd_entry *) malloc(sizeof(pwd_entry));
			dllist_entry_init(&entry->entry);
			dllist_init(&entry->acl_entries);
			entry->username = strdup(username);
			entry->password = strdup(password);
			dllist_push_back(&conf->passwords, &entry->entry);
		}
	}
	return true;
}

/*
 * (read|write)?[ \t]+[^ \t]+
 */
static acl_entry *read_acl_line(const char *line)
{
	acl_entry *entry;
	const char *pos;
	const char *i;
	size_t len;
	int access;

	if (strncmp("deny", line, 4) == 0 && (line[4] == ' ' || line[4] == '\t')) {
		access = MOSQ_ACL_NONE;
		pos = &line[5];
		for (; (*pos == ' ' || *pos == '\t') && *pos != '\0'; ++pos);
	} else if (strncmp("readwrite", line, 9) == 0 && (line[9] == ' ' || line[9] == '\t')) {
		access = MOSQ_ACL_READ | MOSQ_ACL_WRITE;
		pos = &line[10];
		while (*pos == ' ' || *pos == '\t')
			++pos;
	} else if (strncmp("read", line, 4) == 0 && (line[4] == ' ' || line[4] == '\t')) {
		access = MOSQ_ACL_READ;
		pos = &line[5];
		for (; (*pos == ' ' || *pos == '\t') && *pos != '\0'; ++pos);
	} else if (strncmp("write", line, 5) == 0 && (line[5] == ' ' || line[5] == '\t')) {
		access = MOSQ_ACL_WRITE;
		pos = &line[6];
		for (; (*pos == ' ' || *pos == '\t') && *pos != '\0'; ++pos);
	} else {
		access = MOSQ_ACL_READ | MOSQ_ACL_WRITE;
		pos = &line[0];
	}
	for (len = 0, i = pos; *i != '\0' && *i != ' ' && *i != '\t' && *i != '\r' && *i != '\n'; ++len, ++i);
	entry = (acl_entry *) malloc(sizeof(acl_entry));
	dllist_entry_init(&entry->entry);
	entry->access = access;
	entry->topic = (char *)calloc(len + 1, sizeof(char));
	strncpy(entry->topic, pos, len);
	entry->topic[len] = '\0';
	return entry;
}

/*
 * (user)[ \t]+([^ \t]+) (topic|pattern)[ \t]+(read|write)?[ \t][^ \t]+
 *
 * Parse the ACL file and populate user-specific and global ACL lists.
 *
 * be_files *conf
 *   |
 *   +-- passwords
 *         |
 *         +-- pwd_entry (alice)
 *         |     |
 *         |     +-- username = "alice"
 *         |     +-- password = "$7$..."
 *         |     +-- acl_entries
 *         |           |
 *         |           +-- acl_entry
 *         |           |     access = READ | WRITE
 *         |           |     topic = "/alice/#"
 *         |           +-- acl_entry
 *         |                 ...
 *         |                 ...
 *         |
 *         +-- pwd_entry (bob)
 *         |     |
 *         |     +-- username = "bob"
 *         |     +-- password = "$7$..."
 *         |     +-- acl_entries
 *         |           |....
 *
 * static dllist acl_entries
 *   |
 *   +-- acl_entry
 *         access = READ
 *         topic = "/public/#"
 *
 * Notes:
 *   - Each user can have multiple ACL entries.
 *   - "topic" rules are added to the current user's ACL list.
 *   - "pattern" rules are added to the global ACL list.
 *   - A "topic" rule without a preceding "user" is also added
 *     to the global ACL list in this implementation.
 *   - If a user is not found, a new pwd_entry is created with
 *     password = NULL.
 */
static bool read_acl(be_files * conf, FILE * file)
{
	char line[512];
	char *pos;
	char *username;
	acl_entry *entry;
	pwd_entry *pwd = NULL;

	while (fgets(line, sizeof(line), file) != NULL) {
		if (line[0] == '#')
			continue;
		for (pos = line; *pos != '\0' && (*pos == ' ' || *pos == '\t'); ++pos);
		if (*pos == '\r' || *pos == '\n')
			continue;
		if (strncmp("user", pos, 4) == 0) {
			for (pos = pos + 4; (*pos == ' ' || *pos == '\t') && *pos != '\0'; ++pos);
			username = pos;
			pos = strchr(username, '\r');
			if (pos != NULL)
				*pos = '\0';
			pos = strchr(username, '\n');
			if (pos != NULL)
				*pos = '\0';
			pwd = find_pwd(conf, username);
			if (pwd == NULL) {
				pwd = (pwd_entry *) malloc(sizeof(pwd_entry));
				dllist_entry_init(&pwd->entry);
				dllist_init(&pwd->acl_entries);
				pwd->username = strdup(username);
				pwd->password = NULL;
				dllist_push_back(&conf->passwords, &pwd->entry);
			}
		} else if (strncmp("topic", pos, 5) == 0) {
			for (pos = pos + 5; (*pos == ' ' || *pos == '\t') && *pos != '\0'; ++pos);
			entry = read_acl_line(pos);
			if (pwd != NULL)
				dllist_push_back(&pwd->acl_entries, &entry->entry);
			else
				dllist_push_back(&acl_entries, &entry->entry);
		} else if (strncmp("pattern", pos, 7) == 0) {
			for (pos = pos + 7; (*pos == ' ' || *pos == '\t') && *pos != '\0'; ++pos);
			entry = read_acl_line(pos);
			dllist_push_back(&acl_entries, &entry->entry);
		} else {
			_log(MOSQ_LOG_WARNING, "[FILES] read_acl failed to parse line: %s", line);
		}
	}
	return true;
}

/*
 * be_files_init()
 *   |
 *   +-- Initialize be_files
 *   |      |
 *   |      +-- Initialize passwords list
 *   |      +-- Initialize acl_checks
 *   |
 *   +-- read_passwords()
 *   |      |
 *   |      +-- Create pwd_entry
 *   |      +-- Initialize empty ACL lists
 *   |
 *   +-- read_acl()
 *          |
 *          +-- Find or create pwd_entry
 *          +-- Add acl_entry to user's ACL list
 *          +-- Add acl_entry to global ACL list
 *   |
 *   +-- Return be_files *conf
 */
void *be_files_init()
{
	const char *path;
	FILE *file;
	be_files *const conf = (be_files *) malloc(sizeof(be_files));

	dllist_init(&conf->passwords);
	conf->acl_checks = false;

	/* Read password file. */
	path = p_stab("password_file");
	file = (path == NULL) ? NULL : fopen(path, "r");
	if (path != NULL && file == NULL) {
		_log(MOSQ_LOG_ERR, "[FILES] INIT failed to open password file: %s", path);
		be_files_destroy(conf);
		return NULL;
	}
	if (file != NULL) {
		read_passwords(conf, file);
		fclose(file);
	}

	/* Read ACL file. */
	path = p_stab("acl_file");
	conf->acl_checks = path != NULL;
	file = (path == NULL) ? NULL : fopen(path, "r");
	if (path != NULL && file == NULL) {
		_log(MOSQ_LOG_ERR, "[FILES] INIT failed to open ACL file: %s", path);
		be_files_destroy(conf);
		return NULL;
	}
	if (file != NULL) {
		read_acl(conf, file);
		fclose(file);
	}

	return conf;
}

static void free_acl(dllist * list)
{
	acl_entry *acl;

	while (!dllist_empty(list)) {
		acl = dllist_entry_element(list->head.next, acl_entry, entry);
		dllist_entry_remove(&acl->entry);
		if (acl->topic)
			free(acl->topic);
		free(acl);
	}
}

static int do_aclcheck(dllist * acl_list,
		           const char *clientid,
		           const char *username,
		           const char *topic,
		           int access)
{
	char buf[512];
	bool ret;
	acl_entry *acl;
	const char *t;
	const char *si;
	char *di;
	int result = BACKEND_DEFER;

	dllist_for_each_element(acl_list, acl, entry) {
		/*
		* Expand %u and %c in ACL topic patterns.
		*
		* Example:
		*   pattern readwrite /users/%u/device/%c/#
		*   username = "alice"
		*   clientid = "device001"
		*   expanded = /users/alice/device/device001/#
		*/
		for (si = acl->topic, di = buf; *si != '\0';) {
			switch (*si) {
			case '%':
				++si;
				switch (*si) {
				case 'c':
					++si;
					for (t = clientid; *t != '\0'; ++di, ++t) {
						if ((size_t)(di - buf) >= sizeof(buf) - 1) {
							_log(LOG_DEBUG, "[FILES] ACL topic expansion exceeds buffer size (%zu bytes): topic='%s'", sizeof(buf), acl->topic);
							return BACKEND_DEFER;
						}
						*di = *t;
					}
					break;
				case 'u':
					++si;
					/* Check whether username can be NULL. username == NULL ? */
					for (t = username; *t != '\0'; ++di, ++t) {
						if ((size_t)(di - buf) >= sizeof(buf) - 1) {
							_log(LOG_DEBUG, "[FILES] ACL topic expansion exceeds buffer size (%zu bytes): topic='%s'", sizeof(buf), acl->topic);
							return BACKEND_DEFER;
						}
						*di = *t;
					}
					break;
				default:
					if ((size_t)(di - buf) >= sizeof(buf) - 1) {
						_log(LOG_DEBUG, "[FILES] ACL topic expansion exceeds buffer size (%zu bytes): topic='%s'", sizeof(buf), acl->topic);
						return BACKEND_DEFER;
					}
					*di++ = *si;
					break;
				}
				break;
			default:
				if ((size_t)(di - buf) >= sizeof(buf) - 1) {
					_log(LOG_DEBUG, "[FILES] ACL topic expansion exceeds buffer size (%zu bytes): topic='%s'", sizeof(buf), acl->topic);
					return BACKEND_DEFER;
				}
				*di++ = *si++;
				break;
			}
		}
		*di = '\0';

		/* READ / WRITE: topic is an actual topic name. */
		if (mosquitto_topic_matches_sub(buf, topic, &ret) != MOSQ_ERR_SUCCESS) {
			_log(MOSQ_LOG_ERR, "[FILES] ACL invalid topic '%s'", buf);
		} else {
			/* topic deny /test/private/# */
			if (ret && acl->access == MOSQ_ACL_NONE)
				return BACKEND_DENY;
			if (ret && (access & acl->access) != 0)
				result = BACKEND_ALLOW;
		}
	}
	return result;
}

/*
 * Username pattern ACL.
 *
 * Example:
 *   user u_*
 *   topic read /stress/device/+/data
 */
static int do_user_pattern_aclcheck(be_files *conf,
                                   const char *clientid,
                                   const char *username,
                                   const char *topic,
                                   int access)
{
    pwd_entry *pwd;
    int ret = BACKEND_DEFER;
    int user_ret;

    if (username == NULL)
        return BACKEND_DEFER;

    dllist_for_each_element(&conf->passwords, pwd, entry) {

        /* Skip entries without username wildcards. */
        if (strpbrk(pwd->username, "*?[") == NULL)
            continue;

        /* Skip the exact match already checked. */
        if (strcmp(pwd->username, username) == 0)
            continue;

        /* Match username pattern. */
        if (fnmatch(pwd->username, username, 0) != 0)
            continue;

        user_ret = do_aclcheck(&pwd->acl_entries, clientid, username, topic, access);

        if (user_ret == BACKEND_DENY)
            return BACKEND_DENY;

        if (user_ret == BACKEND_ALLOW)
            ret = BACKEND_ALLOW;
    }

    return ret;
}

void be_files_destroy(void *handle)
{
	be_files *const conf = (be_files *) handle;
	pwd_entry *pwd;

	while (!dllist_empty(&conf->passwords)) {
		pwd = dllist_entry_element(conf->passwords.head.next, pwd_entry, entry);
		dllist_entry_remove(&pwd->entry);
		if (pwd->username)
			free(pwd->username);
		if (pwd->password)
			free(pwd->password);
		free_acl(&pwd->acl_entries);
		free(pwd);
	}

	free_acl(&acl_entries);

	free(conf);
}

int be_files_getuser(void *handle,
		            const char *username,
		            const char *password,
		            char **phash, const char *clientid)
{
	be_files *const conf = (be_files *) handle;
	pwd_entry *entry = find_pwd(conf, username);

	*phash = (entry == NULL || entry->password == NULL) ? NULL : strdup(entry->password);
	return BACKEND_DEFER;
}

int be_files_superuser(void *handle, const char *username)
{
	return 0;
}

int be_files_aclcheck(void *handle,
		          const char *clientid,
		          const char *username,
		          const char *topic,
		          int access)
{
	be_files *const conf = (be_files *) handle;
	pwd_entry *pwd = username != NULL ? find_pwd(conf, username) : NULL;
	int ret = BACKEND_DEFER;
	int pattern_ret = BACKEND_DEFER;
	int global_ret = BACKEND_DEFER;

	if (!conf->acl_checks)
		return BACKEND_ALLOW;

	/*
	 * SUBSCRIBE: allow the subscription filter.
	 * Actual message delivery is controlled by READ ACL.
     */
	if (access == MOSQ_ACL_SUBSCRIBE) {
		/* Allow subscription; actual message delivery is checked by READ ACL. */
		_log(LOG_DEBUG, "[FILES] aclcheck(%s, %s, SUBSCRIBE) ALLOWED by files (READ ACL enforced on delivery)", username, topic);
		return BACKEND_ALLOW;
	}

	/*
	 * Check user-specific ACL. 
	 * (passwords->pwd_entry->acl_entries)
	 */
	if (pwd != NULL) {
		ret = do_aclcheck(&pwd->acl_entries, clientid, username, topic, access);
		if(ret == BACKEND_DENY)
			return BACKEND_DENY;
	}

	/* Check username pattern ACL. */
	pattern_ret = do_user_pattern_aclcheck(conf, clientid, username, topic, access);

	if (pattern_ret == BACKEND_DENY)
		return BACKEND_DENY;

	if (pattern_ret == BACKEND_ALLOW)
		ret = BACKEND_ALLOW;

	if (dllist_empty(&acl_entries))
		return ret;

	/*
	 * Check global ACL.
	 * (static dllist->acl_entries value)
	 * when the ret is BACKEND_ALLOW or BACKEND_DEFER
	 */
	global_ret = do_aclcheck(&acl_entries, clientid, username, topic, access);
	if(global_ret == BACKEND_DENY)
		return BACKEND_DENY;

	/* BACKEND_ALLOW */
	if (ret == BACKEND_ALLOW || global_ret == BACKEND_ALLOW)
		return BACKEND_ALLOW;

	return BACKEND_DEFER;
}

int be_files_aclpatterns_available(void)
{
	return !dllist_empty(&acl_entries);
}

int be_files_aclpatterns_check(const char *clientid,
			           const char *username,
			           const char *topic,
			           int access)
{
	return do_aclcheck(&acl_entries, clientid, username, topic, access);
}

#endif	/* // BE_FILES */
