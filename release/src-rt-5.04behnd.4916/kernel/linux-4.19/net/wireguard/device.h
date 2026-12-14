/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2015-2019 Jason A. Donenfeld <Jason@zx2c4.com>. All Rights Reserved.
 */

#ifndef _WG_DEVICE_H
#define _WG_DEVICE_H

#include "junk.h"
#include "noise.h"
#include "allowedips.h"
#include "peerlookup.h"
#include "cookie.h"
#include "magic_header.h"

#include <linux/types.h>
#include <linux/netdevice.h>
#include <linux/workqueue.h>
#include <linux/mutex.h>
#include <linux/net.h>
#include <linux/ptr_ring.h>
#include <linux/seqlock.h>

struct wg_device;

struct multicore_worker {
	void *ptr;
	struct work_struct work;
};

struct crypt_queue {
	struct ptr_ring ring;
	struct multicore_worker __percpu *worker;
	int last_cpu;
};

struct prev_queue {
	struct sk_buff *head, *tail, *peeked;
	struct { struct sk_buff *next, *prev; } empty; // Match first 2 members of struct sk_buff.
	atomic_t count;
};

struct wg_awg_config {
	struct magic_header headers[4];
	u16 junk_size[4];
	u16 jc;
	u16 jmin;
	u16 jmax;
	bool advanced_security;
};

struct wg_device {
	struct net_device *dev;
	struct crypt_queue encrypt_queue, decrypt_queue, handshake_queue;
	struct sock __rcu *sock4, *sock6;
	struct net __rcu *creating_net;
	struct noise_static_identity static_identity;
	struct workqueue_struct *packet_crypt_wq,*handshake_receive_wq, *handshake_send_wq;
	struct cookie_checker cookie_checker;
	struct pubkey_hashtable *peer_hashtable;
	struct index_hashtable *index_hashtable;
	struct allowedips peer_allowedips;
	struct mutex device_update_lock, socket_update_lock;
	struct list_head device_list, peer_list;
	atomic_t handshake_queue_len;
	unsigned int num_peers, device_update_gen;
	u32 fwmark;
	u16 incoming_port;

	struct jp_spec ispecs[5];
	struct mutex ispecs_lock;
	seqlock_t awg_lock;
	struct wg_awg_config awg;
};

int wg_device_init(void);
void wg_device_uninit(void);
int wg_device_validate_awg(struct wg_device *wg, const struct wg_awg_config *cfg);

/* Packet processing can run in softirq context. Only copy scalar fields
 * here. The dynamically allocated I1-I5 templates use ispecs_lock.
 */
static inline struct wg_awg_config wg_awg_snapshot(struct wg_device *wg)
{
	struct wg_awg_config cfg;
	unsigned int seq;

	do {
		seq = read_seqbegin(&wg->awg_lock);
		cfg = wg->awg;
	} while (read_seqretry(&wg->awg_lock, seq));
	return cfg;
}

#endif /* _WG_DEVICE_H */
