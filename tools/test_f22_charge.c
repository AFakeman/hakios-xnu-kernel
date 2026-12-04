/* SPDX-License-Identifier: APSL-2.0
 * Host checks: clang -std=c11 -Wall -Wextra -Werror -fsanitize=undefined
 * tools/test_f22_charge.c -o /tmp/test-f22-charge && /tmp/test-f22-charge
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include "../xnu/files/bsd/dev/redwood_f22_charge.h"
int main(void) {
 assert(f22_current_ua(0) == 0);
 assert(f22_current_ua(0xffff) == 0);
 assert(f22_current_ua(1000) == 381470);
 assert(f22_current_ua(65535-1000) == -381470);
 assert(f22_charge_delta_pah(2048,0) == 108507000);
 assert(f22_charge_delta_pah(0,2048) == -108507000);
 assert(f22_charge_delta_pah(1024,0xfffffc00) == 108507000);
 assert(f22_charge_delta_pah(0xfffffc00,1024) == -108507000);
 for (unsigned source=0; source<8; source++) {
  assert(f22_input_ma(source,false,false) <= 1500);
  assert(f22_input_ma(source,true,false) <= 1500);
 }
 assert(f22_input_ma(1,true,true)==0);
 assert(f22_input_ma(1,false,false)==100 && f22_input_ma(1,true,false)==500);
 assert(f22_input_ma(2,false,false)==1500 && f22_input_ma(3,false,false)==1500);
 assert(f22_input_ma(5,false,false)==500 && f22_input_ma(6,false,false)==500);
 for (unsigned source=0; source<8; source++) {
  uint8_t good=(uint8_t)((source<<5)|4);
  assert(f22_charge_allowed(good,0)==(source!=0 && source!=4 && source!=7));
  assert(!f22_charge_allowed(good&~4,0));
  assert(!f22_charge_allowed(good,0x10));
  assert(!f22_charge_allowed(good,0x20));
  assert(!f22_charge_allowed(good,0x30));
  assert(!f22_charge_allowed(good,0x08));
  assert(!f22_charge_allowed(good,1));
  assert(!f22_charge_allowed(good,4));
  assert(!f22_charge_allowed(good,7));
  assert(!f22_charge_allowed(good,5));
  assert(!f22_charge_allowed(good,6));
 }
 assert(f22_charge_allowed(0x34,0x80)); /* recover a watchdog expiry */
 assert(f22_charge_allowed(0x34,2) && f22_charge_allowed(0x34,3)); /* hardware JEITA derates */
 return 0;
}
