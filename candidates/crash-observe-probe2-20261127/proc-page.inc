/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Rows 22-29 only. main[21] and main[30] are never written here.
 * Call after panel_console(): rows 22-24 may otherwise hold console logs. */

static const char *const enuma_bp_fixed_names[ENUMA_BP_FIXED_SLOTS] = {
	"mobileactivationd", "containermanagerd", "securityd", "lsd"
};

static const struct enuma_bp_entry *
enuma_bp_find_name(const struct enuma_bp_crash *crash, const char *name)
{
	for (unsigned i = 0; i < ENUMA_BP_TABLE_SLOTS; ++i) {
		const struct enuma_bp_entry *entry = &crash->entry[i];
		if (entry->used && strcmp(entry->name, name) == 0)
			return entry;
	}
	return NULL;
}

static void
enuma_bp_count(char *dst, size_t cap, uint32_t value)
{
	if (value == UINT32_MAX)
		snprintf(dst, cap, "SAT");
	else
		snprintf(dst, cap, "%u", value);
}

static void
enuma_bp_entry_line(char *text, size_t cap, const char *name,
    const struct enuma_bp_entry *entry)
{
	if (entry == NULL) {
		snprintf(text, cap, "%-17.17s not observed", name);
		return;
	}
	char exec[12], exit[12], crash[12], reason[28], pc[20], lr[20];
	enuma_bp_count(exec, sizeof(exec), entry->exec_cnt);
	enuma_bp_count(exit, sizeof(exit), entry->exit_cnt);
	enuma_bp_count(crash, sizeof(crash), entry->crash_cnt);
	if (entry->reason_valid)
		snprintf(reason, sizeof(reason), "%x:%llx", entry->ns,
		    (unsigned long long)entry->code);
	else
		snprintf(reason, sizeof(reason), "none");
	if (entry->pc_valid) {
		snprintf(pc, sizeof(pc), "%llx", (unsigned long long)entry->pc);
		snprintf(lr, sizeof(lr), "%llx", (unsigned long long)entry->lr);
	} else {
		snprintf(pc, sizeof(pc), "n/a");
		snprintf(lr, sizeof(lr), "n/a");
	}
	/* Important crash fields come first; the tail is truncated by
	 * panel_line() if a very long name and all counters are at max. */
	snprintf(text, cap, "%-17.17s p=%x r=%x s=%x n=%s pc=%s lr=%s e=%s x=%s c=%s",
	    name, (unsigned)entry->pid, (unsigned)entry->rv, (unsigned)entry->sig,
	    reason, pc, lr, exec, exit, crash);
}

static void
panel_crash_events(struct panel_page *page, const struct enuma_bp_proc_events *snap)
{
	char text[PANEL_COLS];
	if (snap == NULL) {
		panel_line(&page->main[22], "CRASH snapshot busy (retry next refresh)",
		    PANEL_CYAN, 0);
		return;
	}

	const struct enuma_bp_crash *crash = &snap->crash;
	char exits[12], crashes[12], seq[12];
	enuma_bp_count(exits, sizeof(exits), crash->exit_total);
	enuma_bp_count(crashes, sizeof(crashes), crash->crash_total);
	enuma_bp_count(seq, sizeof(seq), crash->gen);

	/* Dynamic selection: fixed names are excluded. A dynamic entry is a
	 * candidate after WIFSIGNALED or a non-zero normal exit. Rank by crash
	 * count, then by the latest event sequence. */
	const struct enuma_bp_entry *dynamic[ENUMA_BP_TABLE_SLOTS];
	unsigned found = 0;
	for (unsigned i = 0; i < ENUMA_BP_TABLE_SLOTS; ++i) {
		const struct enuma_bp_entry *entry = &crash->entry[i];
		if (!entry->used || enuma_bp_fixed_classify(entry->name) >= 0)
			continue;
		if (entry->crash_cnt == 0 && !enuma_bp_nonzero_exit(entry->rv))
			continue;
		dynamic[found++] = entry;
	}
	for (unsigned i = 0; i < found; ++i) {
		unsigned best = i;
		for (unsigned j = i + 1; j < found; ++j) {
			const struct enuma_bp_entry *a = dynamic[best], *b = dynamic[j];
			if (b->crash_cnt > a->crash_cnt ||
			    (b->crash_cnt == a->crash_cnt && b->gen > a->gen))
				best = j;
		}
		if (best != i) {
			const struct enuma_bp_entry *tmp = dynamic[i];
			dynamic[i] = dynamic[best];
			dynamic[best] = tmp;
		}
	}
	const unsigned shown = found < ENUMA_BP_DYNAMIC_SLOTS ? found : ENUMA_BP_DYNAMIC_SLOTS;
	const unsigned ovf = found - shown;
	char ovf_text[12];
	enuma_bp_count(ovf_text, sizeof(ovf_text), (uint32_t)ovf);
	snprintf(text, sizeof(text),
	    "CRASH exit=%s crash=%s ovf=%s gen=%s | pc/lr raw EL0 VA, no slide",
	    exits, crashes, ovf_text, seq);
	panel_line(&page->main[22], text, PANEL_CYAN, 0);

	for (unsigned i = 0; i < ENUMA_BP_FIXED_SLOTS; ++i) {
		enuma_bp_entry_line(text, sizeof(text), enuma_bp_fixed_names[i],
		    enuma_bp_find_name(crash, enuma_bp_fixed_names[i]));
		panel_line(&page->main[23 + i], text, PANEL_WHITE, 0);
	}
	for (unsigned i = 0; i < shown; ++i) {
		enuma_bp_entry_line(text, sizeof(text), dynamic[i]->name, dynamic[i]);
		panel_line(&page->main[27 + i], text, PANEL_WHITE, 0);
	}
}
