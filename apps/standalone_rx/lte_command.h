/* SPDX-License-Identifier: AGPL-3.0-or-later */
#pragma once
#include "search.h"
#include "cell_search.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static int lte_search(bool synthetic)
{
	if (synthetic) {
		/* Only synthesis needs extended time at idle priority. */
		UBaseType_t priority = uxTaskPriorityGet(NULL);
		vTaskPrioritySet(NULL, tskIDLE_PRIORITY);
		uint32_t seed = 42;
		cs_synth_words(IQ_BUFFER, IQ_WORDS, 3300, 123, 0, 12000, 150, 40, &seed);
		vTaskPrioritySet(NULL, priority);
		vTaskDelay(1);
	}
#ifdef LTE_REUSE_CAPTURE
	/* The pinned ESP32C3 and ESP32C6 drivers reserve the 64 KiB below IQ_BUFFER.
	 * Access it only after the capture engine returns ownership to the CPU. */
	float (*phases)[2048] = (void *)((uintptr_t)IQ_BUFFER - 65536);
	int pci = search_snapshot(IQ_BUFFER, IQ_WORDS, phases);
#else
	int pci = search_words(IQ_BUFFER, IQ_WORDS);
#endif
	return pci;
}

/* Included by ESP-SDR's burst command dispatcher after the target defines
 * spectrum_acquire. Consume the native snapshot before the next capture. */
static bool lte_command(const char *line)
{
	if (strncmp(line, "LTE ", 4)) return false;
	if (!strcmp(line, "LTE TEST")) {
		reply(lte_search(true) == 123 ? "LTE TEST OK\n" : "ERR LTE test\n");
		return true;
	}
	unsigned first, last, bursts;
	char extra;
	bool sweep = !strncmp(line, "LTE SCAN ", 9);
	bool valid;
	if (sweep) {
		valid = sscanf(line + 9, "%u %u %u %c", &first, &last, &bursts, &extra) == 3;
	} else {
		valid = sscanf(line + 4, "%u %u %c", &first, &bursts, &extra) == 2;
		if (valid) last = first;
	}
	/* Bound the total number of captures because the dispatcher is synchronous. */
	if (!valid || first < 1840 || last > 2690 || first > last ||
	    !bursts || bursts > 100 / (last - first + 1)) {
		reply("ERR LTE [SCAN] <first MHz> [last MHz] <bursts> (1840-2690, 100 total max)\n");
		return true;
	}
	for (unsigned mhz = first; mhz <= last; mhz++) {
		uint8_t hits[504] = {0};
		frequency_mhz = mhz;
		rx_ready = false;
		prepare_rx();
		for (unsigned i = 0; i < bursts; i++) {
			const uint32_t *words;
			unsigned elapsed;
			/* PSS repeats every 5 ms. Stagger starts within the 1 ms RTOS
			 * tick so a periodic search cannot always miss the same symbol. */
			esp_rom_delay_us((i * 337u) % 1000u);
			if (!spectrum_acquire(IQ_WORDS, 6, &words, &elapsed)) {
				reply("ERR LTE capture\n");
				return true;
			}
			int64_t start = esp_timer_get_time();
			int pci = lte_search(false);
			if (pci == -2) {
				reply("ERR LTE workspace\n");
				return true;
			}
			if (pci >= 0 && pci < 504) hits[pci]++;
			char result[96];
			snprintf(result, sizeof(result), "LTE %u MHz burst %u PCI %d search %ld ms\n",
				 mhz, i + 1, pci, (long)((esp_timer_get_time() - start) / 1000));
			reply(result);
			vTaskDelay(1 + i % 5);
		}
		if (sweep) {
			for (unsigned pci = 0; pci < 504; pci++) {
				if (hits[pci] < 2) continue;
				char summary[80];
				snprintf(summary, sizeof(summary), "REPEAT %u MHz PCI %u hits %u/%u\n",
					 mhz, pci, (unsigned)hits[pci], bursts);
				reply(summary);
			}
		}
	}
	reply("END\n");
	return true;
}
