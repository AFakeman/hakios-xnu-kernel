/* SPDX-License-Identifier: APSL-2.0
 * GSL1691 touch probe for the F22 Pro, enabled only by f22_touch=1|2 on this board.
 * Facts from this phone's live FDT/pinctrl: I2C0 SDA82/SCL83 (internal pull-ups),
 * touch shutdown/reset GPIO52 (mode 0), interrupt GPIO1, supply MT6358 VLDO28.
 * GPIO layout per the MT6768 port's redwood_mtkcam.c; protocol, address and register
 * facts per MicromaxOSS/note_1_android_kernel ab49485f,
 * drivers/input/touchscreen/mediatek/GSL1691/gsl_ts_driver.c.
 * Independent implementation: GPIO open-drain I2C; no firmware download.
 *   f22_touch=1: read-only (status/report reads, address ACK checks, pin state).
 *   f22_touch=2: additionally, once, raise GPIO52 and run the vendor resume
 *                register sequence (the same as Android's screen-on path).
 *   f22_touch=4: additionally accept a firmware table through kern.redwood.f22.touchfw:
 *                5-byte entries {register, u32 value LE}, register 0xf0 selects a page.
 *                The table is the phone's own, supplied privately at run time; none is
 *                stored in this source. Load order follows the vendor's sw_init.
 *   f22_touch=5: everything at boot, for iOS: power, wake and load the table compiled in from
 *                redwood_gsl1691_fw.h beside this file, which tools/mktouchfw_f22pro.py makes from the
 *                phone's own Android kernel (never in git; without it f22_touch=5 reports ENOENT),
 *                then redwood_f22.c's input thread polls.
 *   f22_touch=3: before that, if VLDO28 is off and its voltage selector equals the value
 *                Android uses (0x100 at 0x1e3c), set its enable bit (0x1d32 bit 0).
 * PMIC (MT6358, HWCID 0x5820) access is the WACS2 channel of the wrapper at 0x1000d000,
 * serialized with the other kernel users by redwood_pwrap_lock(). VLDO28 registers were
 * confirmed on this phone through Android's pmic_access while the regulator was enabled.
 * The I2C pins' exact mux/direction/output state is restored after every request.
 */
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/errno.h>
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
static vm_offset_t gpio,pwrap;
extern void redwood_pwrap_lock(void);
extern void redwood_pwrap_unlock(void);
#define SCL (1u<<19)
#define SDA (1u<<18)
#define PINS (SCL|SDA)
#define RST_PIN 52u
#define INT_PIN 1u
#define GSL_ADDR 0x40u
#define CHARGER_ADDR 0x6bu
static uint32_t errors, transfers, wake_state, power_state, pmic_before, fw_state, fw_entries, fw_status;
#define PMIC_HWCID 0x0008u
#define VLDO28_EN 0x1d32u
#define VLDO28_VOSEL 0x1e3cu
static int pwrap_wait(uint32_t state) {
    for(unsigned i=0;i<200000;i++)if(((*(volatile uint32_t *)(pwrap+0xc24)>>16)&7u)==state)return 1;
    return 0;
}
static int pmic_read(uint32_t reg,uint16_t *v) {
    int ok=0;redwood_pwrap_lock();
    if(pwrap_wait(0)){*(volatile uint32_t *)(pwrap+0xc20)=(reg>>1)<<16;
        if(pwrap_wait(6)){*v=(uint16_t)*(volatile uint32_t *)(pwrap+0xc24);*(volatile uint32_t *)(pwrap+0xc28)=1;ok=1;}}
    redwood_pwrap_unlock();return ok;
}
static int pmic_write(uint32_t reg,uint16_t v) {
    int ok=0;redwood_pwrap_lock();
    if(pwrap_wait(0)){*(volatile uint32_t *)(pwrap+0xc20)=(1u<<31)|((reg>>1)<<16)|v;ok=pwrap_wait(0);}
    redwood_pwrap_unlock();return ok;
}
/* Packed: bit31 read ok, bits 30..16 HWCID>>4 sanity, bits 15..8 VOSEL>>4 low byte, bits 7..0 EN. */
static uint32_t pmic_snapshot(void) {
    uint16_t id=0,en=0,vo=0;
    if(!pmic_read(PMIC_HWCID,&id)||!pmic_read(VLDO28_EN,&en)||!pmic_read(VLDO28_VOSEL,&vo))return 0;
    return 1u<<31|(uint32_t)(id>>4)<<16|(uint32_t)((vo>>4)&0xff)<<8|(en&0xff);
}
/* Bits: 1 attempted, 2 already on, 4 refused (id/voltage mismatch), 8 write ok, 16 reads back on. */
static uint32_t power_on(void) {
    uint16_t id=0,en=0,vo=0;
    if(!pmic_read(PMIC_HWCID,&id)||!pmic_read(VLDO28_EN,&en)||!pmic_read(VLDO28_VOSEL,&vo))return 4;
    if(id!=0x5820||vo!=0x100)return 1|4;
    if(en&1)return 1|2;
    uint32_t s=1;
    if(pmic_write(VLDO28_EN,(uint16_t)(en|1)))s|=8;
    delay(10000);
    if(pmic_read(VLDO28_EN,&en)&&(en&1))s|=16;
    delay(20000);
    return s;
}
static uint32_t rd(unsigned reg) {return *(volatile uint32_t *)(gpio+reg);}
static void wr(unsigned reg,uint32_t v) {*(volatile uint32_t *)(gpio+reg)=v;__asm__ volatile("dsb sy" ::: "memory");}
/* Generic MT6768 GPIO: DIR 0x000, DOUT 0x100, DIN 0x200 (32 pins/0x10), MODE 0x300 (8 pins/0x10). */
static uint32_t pin_state(unsigned pin) {
    uint32_t bit=1u<<(pin%32),bank=(pin/32)*0x10;
    uint32_t mode=(rd(0x300+(pin/8)*0x10)>>((pin%8)*4))&15u;
    return mode<<4|((rd(bank)&bit)?4u:0)|((rd(0x100+bank)&bit)?2u:0)|((rd(0x200+bank)&bit)?1u:0);
}
static void pin_output(unsigned pin,int high) {
    uint32_t bit=1u<<(pin%32),bank=(pin/32)*0x10;
    wr(0x100+bank+(high?4:8),bit);wr(bank+4,bit);
}
static void line(uint32_t pin,int release) {
    if(release)wr(0x28,pin);
    else{wr(0x128,pin);wr(0x24,pin);}
    delay(3);
}
static int clock_up(void) {
    line(SCL,1);
    for(unsigned i=0;i<200;i++){if(rd(0x220)&SCL)return 1;delay(3);}
    return 0;
}
static int start_bus(void) {line(SDA,1);if(!clock_up())return 0;line(SDA,0);line(SCL,0);return 1;}
static void stop_bus(void) {line(SDA,0);(void)clock_up();line(SDA,1);}
static int send_byte(uint8_t v) {
    for(unsigned i=0;i<8;i++){line(SDA,(v&0x80)!=0);if(!clock_up())return 0;line(SCL,0);v<<=1;}
    line(SDA,1);if(!clock_up())return 0;int ack=!(rd(0x220)&SDA);line(SCL,0);return ack;
}
static int read_byte(uint8_t *v,int ack) {
    *v=0;line(SDA,1);
    for(unsigned i=0;i<8;i++){if(!clock_up())return 0;*v=(uint8_t)((*v<<1)|((rd(0x220)&SDA)!=0));line(SCL,0);}
    line(SDA,!ack);if(!clock_up())return 0;line(SCL,0);line(SDA,1);return 1;
}
static int probe_addr(uint8_t addr) {
    int ok=start_bus();if(ok)ok=send_byte((uint8_t)(addr<<1));stop_bus();transfers++;return ok;
}
static int read_reg(uint8_t reg,uint8_t *buf,unsigned n) {
    int ok=start_bus();
    if(ok)ok=send_byte(GSL_ADDR<<1);
    if(ok)ok=send_byte(reg);
    stop_bus();
    if(ok)ok=start_bus();
    if(ok)ok=send_byte(GSL_ADDR<<1|1);
    for(unsigned i=0;ok&&i<n;i++)ok=read_byte(buf+i,i+1<n);
    stop_bus();transfers++;if(!ok)errors++;return ok;
}
static int write_bytes(uint8_t reg,const uint8_t *buf,unsigned n) {
    int ok=start_bus();
    if(ok)ok=send_byte(GSL_ADDR<<1);
    if(ok)ok=send_byte(reg);
    for(unsigned i=0;ok&&i<n;i++)ok=send_byte(buf[i]);
    stop_bus();transfers++;if(!ok)errors++;return ok;
}
static int write_reg(uint8_t reg,uint8_t b0) {
    uint8_t buf[4]={b0,0,0,0};
    return write_bytes(reg,buf,4);
}
/* Vendor resume path: shutdown pin high, pulse, reset core, start core. Bits record each step. */
static uint32_t wake(void) {
    if((pin_state(RST_PIN)>>4)!=0)return 0x100; /* refuse: GPIO52 not in GPIO mode */
    uint32_t s=1;
    pin_output(RST_PIN,1);delay(20000);
    pin_output(RST_PIN,0);delay(20000);
    pin_output(RST_PIN,1);delay(20000);
    if(probe_addr(GSL_ADDR))s|=2;
    if(write_reg(0xe4,0x04))s|=4;
    delay(5000);
    if(write_reg(0xbc,0x00))s|=8;
    delay(5000);
    if(write_reg(0x88,0x01))s|=16;
    delay(5000);
    if(write_reg(0xe0,0x00))s|=32;
    delay(20000);
    return s;
}
static uint32_t saved_mode,saved_dir,saved_dout;
static volatile uint32_t bus_held;
static void bus_acquire(void) {
    bus_held=1;
    saved_mode=rd(0x3a0)&0xff00u;saved_dir=rd(0x20)&PINS;saved_dout=rd(0x120)&PINS;
    /* Release before selecting GPIO mode; never actively drive a high level. */
    wr(0x28,PINS);wr(0x3a0,rd(0x3a0)&~0xff00u);
}
static void bus_release(void) {
    line(SDA,1);line(SCL,1);
    wr(0x124,saved_dout);wr(0x128,PINS&~saved_dout);wr(0x24,saved_dir);wr(0x28,PINS&~saved_dir);
    wr(0x3a0,(rd(0x3a0)&~0xff00u)|saved_mode);
    bus_held=0;
}
/* Called by loader_return() on the way back to Android, possibly preempting a transfer on this
 * CPU, so without the mutex. Finish any byte a slave is driving (SDA low) with up to nine SCL
 * pulses, send STOP, and hand the pins back to the I2C controller exactly as they were. A bus
 * left in GPIO mode or with SDA held low stalls Android's I2C0 (charger and touch) until its
 * watchdog resets the phone, which is what one run observed. */
void redwood_f22_touch_quiesce(void);
static volatile uint32_t quiesced;
/* I2C0's other client. The F22 mutex is held by the wrapper in redwood_f22.c,
 * just as for every touch request. Use a repeated START for charger reads.
 * Sharing this bus also shares the return-to-Android recovery path below. */
int redwood_f22_charger_transfer(uint8_t reg,uint8_t *value,bool write);
int redwood_f22_charger_transfer(uint8_t reg,uint8_t *value,bool write) {
    if(quiesced)return ENXIO;
    if(!gpio)gpio=ml_io_map(0x10005000,0x1000);
    if(!gpio)return ENOMEM;
    bus_acquire();
    int ok=start_bus();
    if(ok)ok=send_byte(CHARGER_ADDR<<1);
    if(ok)ok=send_byte(reg);
    if(write) {
        if(ok)ok=send_byte(*value);
    } else {
        if(ok)ok=start_bus();
        if(ok)ok=send_byte(CHARGER_ADDR<<1|1);
        if(ok)ok=read_byte(value,0);
    }
    stop_bus();bus_release();
    return ok?0:EIO;
}
void redwood_f22_touch_quiesce(void) {
    quiesced=1;
    if(!gpio||!bus_held)return;
    line(SDA,1);
    for(unsigned i=0;i<9&&!(rd(0x220)&SDA);i++){(void)clock_up();line(SCL,0);}
    line(SCL,0);line(SDA,0);(void)clock_up();line(SDA,1);
    bus_release();
}
static uint32_t touch_level(void) {
    uint32_t level=0;
    DTEntry chosen;const void *board;unsigned length;
    if(!PE_parse_boot_argn("f22_touch",&level,sizeof level)||(level<1||level>5)||
       SecureDTLookupEntry(NULL,"/chosen",&chosen)!=kSuccess||
       SecureDTGetProperty(chosen,"darwin-board",&board,&length)!=kSuccess||
       length!=sizeof("f22pro")||memcmp(board,"f22pro",sizeof("f22pro")))return 0;
    return level;
}
int redwood_f22_touch_read(uint32_t out[24]) {
    uint32_t level=touch_level();
    if(!level)return ENXIO;
    if(!gpio)gpio=ml_io_map(0x10005000,0x1000);
    if(!pwrap)pwrap=ml_io_map(0x1000d000,0x1000);
    if(!gpio||!pwrap)return ENOMEM;
    if(!pmic_before)pmic_before=pmic_snapshot()|1u<<30;
    if(level>=3&&!power_state)power_state=power_on();
    memset(out,0,24*sizeof(*out));out[0]=4;out[16]=pmic_before;out[17]=power_state;out[18]=pmic_snapshot();out[7]=rd(0x220)&PINS;out[19]=fw_state;out[20]=fw_entries;out[21]=fw_status;
    out[12]=pin_state(RST_PIN);out[13]=pin_state(INT_PIN);
    bus_acquire();out[10]=saved_mode;out[11]=saved_dir;
    if(level>=2&&!wake_state)wake_state=wake();
    out[15]=wake_state;
    out[14]=(probe_addr(GSL_ADDR)?1u:0)|(probe_addr(CHARGER_ADDR)?2u:0);
    uint8_t status[4]={0},header[4]={0},point[4]={0};
    int ok=read_reg(0xb0,status,4);
    out[2]=(uint32_t)status[0]|(uint32_t)status[1]<<8|(uint32_t)status[2]<<16|(uint32_t)status[3]<<24;
    if(ok)ok=read_reg(0x80,header,4);
    out[3]=header[0]&15u;
    if(ok&&out[3]>0&&out[3]<=10) {
        ok=read_reg(0x84,point,4);out[4]=point[2]|((uint32_t)(point[3]&15)<<8);
        out[5]=point[0]|((uint32_t)point[1]<<8);out[6]=point[3]>>4;
    }
    bus_release();
    out[1]=ok?0:1;out[8]=transfers;out[9]=errors;
    return 0;
}

static void reset_pulse(void) {
    pin_output(RST_PIN,0);delay(20000);pin_output(RST_PIN,1);delay(20000);
}
/* Bits: 1 started, 2 table valid, 4 clear ok, 8 reset ok, 16 table written, 32 core started,
 * 64 status 0x5a5a5a5a. A load runs at most once per boot. */
int redwood_f22_touch_load(const uint8_t *fw,uint32_t len) {
    if(touch_level()<4)return ENXIO;
    if(!gpio||!pwrap||!(power_state&(2|16))||!(wake_state&2))return ENODEV;
    if(fw_state)return EALREADY;
    fw_state=1;
    if(len<5||len%5||fw[0]!=0xf0)return EINVAL;
    for(uint32_t i=0;i<len;i+=5)if(fw[i]!=0xf0&&(fw[i]>0x7c||fw[i]%4))return EINVAL;
    fw_state|=2;
    if((pin_state(RST_PIN)>>4)!=0)return EPERM;
    bus_acquire();
    uint32_t s=fw_state;
    reset_pulse();
    if(write_reg(0x80,0x03)){delay(5000);if(write_reg(0xe4,0x04)){delay(5000);if(write_reg(0xe0,0x00))s|=4;}}
    delay(20000);
    reset_pulse();
    if(write_reg(0xe4,0x04)){delay(5000);if(write_reg(0xbc,0x00))s|=8;}
    delay(5000);
    int ok=(s&12)==12;
    uint8_t burst[32];unsigned count=0;uint8_t first=0;
    for(uint32_t i=0;ok&&i<len;i+=5) {
        uint8_t reg=fw[i];
        if(reg==0xf0) {
            if(count){ok=write_bytes(first,burst,count*4);count=0;}
            if(ok)ok=write_bytes(0xf0,fw+i+1,4);
        } else {
            if(count&&(count==8||reg!=first+count*4)){ok=write_bytes(first,burst,count*4);count=0;}
            if(!count)first=reg;
            memcpy(burst+count*4,fw+i+1,4);count++;
        }
        if(ok)fw_entries++;
    }
    if(ok&&count)ok=write_bytes(first,burst,count*4);
    if(ok)s|=16;
    if(ok&&write_reg(0x88,0x01)){delay(5000);if(write_reg(0xe0,0x00))s|=32;}
    delay(20000);
    uint8_t status[4]={0};
    if(read_reg(0xb0,status,4)) {
        fw_status=(uint32_t)status[0]|(uint32_t)status[1]<<8|(uint32_t)status[2]<<16|(uint32_t)status[3]<<24;
        if(fw_status==0x5a5a5a5au)s|=64;
    }
    bus_release();
    fw_state=s;
    return (s&64)?0:EIO;
}

#if __has_include("redwood_gsl1691_fw.h")
#include "redwood_gsl1691_fw.h"
#define F22_TOUCH_BUILTIN 1
#endif
/* f22_touch=5, from the input thread with the F22 mutex held: power, wake, load. */
int redwood_f22_touch_start(uint32_t out[4]);
int redwood_f22_touch_start(uint32_t out[4]) {
    if(touch_level()!=5)return ENXIO;
    if(!gpio)gpio=ml_io_map(0x10005000,0x1000);
    if(!pwrap)pwrap=ml_io_map(0x1000d000,0x1000);
    if(!gpio||!pwrap)return ENOMEM;
    if(!pmic_before)pmic_before=pmic_snapshot()|1u<<30;
    if(!power_state)power_state=power_on();
    if(!wake_state){bus_acquire();wake_state=wake();bus_release();}
    int error;
#ifdef F22_TOUCH_BUILTIN
    error=redwood_f22_touch_load(gsl1691_fw,sizeof gsl1691_fw);
#else
    error=ENOENT;
#endif
    out[0]=power_state;out[1]=wake_state;out[2]=fw_state;out[3]=fw_status;
    return error;
}
/* One look, with the F22 mutex held. The interrupt line (GPIO1, high while the controller has a
 * report) costs one register read; the I2C report is read only when it is high or force is set.
 * out: [0] interrupt level, [1] finger count, [2] raw x, [3] raw y (above 0xfff: flags). */
int redwood_f22_touch_poll(int force,uint32_t out[4]);
int redwood_f22_touch_poll(int force,uint32_t out[4]) {
    if(!gpio||quiesced||!(fw_state&64))return ENXIO;
    out[0]=(rd(0x200)>>INT_PIN)&1u;out[1]=out[2]=out[3]=0;
    if(!out[0]&&!force)return EAGAIN;
    uint8_t header[4]={0},point[4]={0};
    bus_acquire();
    int ok=read_reg(0x80,header,4);
    out[1]=header[0]&15u;
    if(ok&&out[1]>0&&out[1]<=10) {
        ok=read_reg(0x84,point,4);
        out[2]=point[2]|((uint32_t)(point[3]&15)<<8);out[3]=point[0]|((uint32_t)point[1]<<8);
    }
    bus_release();
    return ok?0:EIO;
}
/* The MT6358's keys in TOPSTATUS (0x28), each clear while down: bit 1 the power key (as redwood_mtkkeys.c),
 * bit 3 the home key, which on the F22 is volume up (its device tree's kpd-sw-rstkey, 0x73).
 * Returns bit 0 power down, bit 1 volume up down; -1 unreadable. */
int redwood_f22_pwrkey(void);
int redwood_f22_pwrkey(void) {
    uint16_t top=0;
    if(!pwrap||!pmic_read(0x28,&top))return -1;
    return ((top&2u)?0:1)|((top&8u)?0:2);
}
