/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_LIVE_COPY_H
#define ENUMA_LIVE_COPY_H

/* PE_Video is already declared by the display translation unit. */
extern "C" int enuma_live_copy_begin(const PE_Video *);
extern "C" void enuma_live_copy_done(int, int);
extern "C" void enuma_live_retire(void);

class EnumaLiveCopy {
	int lease;
	bool completed;
public:
	explicit EnumaLiveCopy(const PE_Video *video)
	    : lease(enuma_live_copy_begin(video)), completed(false) {}
	~EnumaLiveCopy() { enuma_live_copy_done(lease, completed); }
	void complete() { completed = true; }
};

#endif
