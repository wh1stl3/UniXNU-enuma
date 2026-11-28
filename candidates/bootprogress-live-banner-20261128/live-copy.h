/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_LIVE_COPY_H
#define ENUMA_LIVE_COPY_H

/* PE_Video and IOMemoryMap are declared by the display translation unit. */
extern "C" int enuma_live_pin_begin(void);
extern "C" void enuma_live_pin_end(void);
extern "C" int enuma_live_copy_begin(const PE_Video *);
extern "C" void enuma_live_copy_done(int);
extern "C" void enuma_live_close(void);
extern "C" void enuma_live_drain(void);
extern "C" int enuma_live_operation_begin(void);
extern "C" void enuma_live_operation_end(void);
extern "C" int enuma_live_update_begin(void);
extern "C" int enuma_live_update_can_commit(void);
extern "C" void enuma_live_update_replaced(void);
extern "C" void enuma_live_update_end(void);

template <typename T> class EnumaLiveReference {
	T &object;
 public:
	explicit EnumaLiveReference(T &o) : object(o) { object.retain(); }
	~EnumaLiveReference() { object.release(); }
	EnumaLiveReference(const EnumaLiveReference &) = delete;
	EnumaLiveReference &operator=(const EnumaLiveReference &) = delete;
};

class EnumaLiveOperation {
	bool admitted;
 public:
	EnumaLiveOperation() : admitted(enuma_live_operation_begin()) {}
	~EnumaLiveOperation() { if (admitted) enuma_live_operation_end(); }
	EnumaLiveOperation(const EnumaLiveOperation &) = delete;
	EnumaLiveOperation &operator=(const EnumaLiveOperation &) = delete;
	explicit operator bool() const { return admitted; }
};

class EnumaLiveCopy {
	IOMemoryMap *const &slot;
	IOMemoryMap *mapping;
	bool lease;
public:
	explicit EnumaLiveCopy(IOMemoryMap *const &current)
	    : slot(current), mapping(nullptr), lease(false) {
		if (enuma_live_pin_begin()) {
			mapping = slot;
			if (mapping)
				mapping->retain();
			enuma_live_pin_end();
		}
	}
	EnumaLiveCopy(const EnumaLiveCopy &) = delete;
	EnumaLiveCopy &operator=(const EnumaLiveCopy &) = delete;
	~EnumaLiveCopy() {
		cancel();
		if (mapping)
			mapping->release();
	}
	IOMemoryMap *get() const { return mapping; }
	bool begin(const PE_Video *video) {
		if (!mapping || !enuma_live_copy_begin(video))
			return false;
		lease = true;
		/* Retirement closes admission before changing the slot. The retained
		 * map was checked against video before prepare; recheck its identity
		 * after admission so those checks and stores use the same generation. */
		if (slot != mapping) {
			cancel();
			return false;
		}
		return true;
	}
	void cancel() {
		if (lease) {
			lease = false;
			enuma_live_copy_done(0);
		}
	}
	void complete() {
		if (lease) {
			lease = false;
			enuma_live_copy_done(1);
		}
	}
};

#endif
