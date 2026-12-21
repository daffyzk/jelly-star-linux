# power each camera sensor, start its mclk (24 mhz), bit-bang its i2c bus and
# read the chip id. pins and rails from the stock device tree.
import gpiod, mmap, os, struct, time
from gpiod.line import Direction, Value, Drive, Bias

CHIP = "/dev/gpiochip0"
TOP = 0x10000000
CAMS = {
    "front(cam1)": dict(scl=138, sda=139, vcama=36, vcamd=37, rst=16, pdn=15,
                        gate_clr=0x58, gate_bit=31),   # cmmclk0 = camtg
    "main(cam0)": dict(scl=146, sda=147, vcama=34, vcamd=35, rst=20, pdn=19,
                       gate_clr=0x68, gate_bit=15, vcama1=18),  # cmmclk2 = camtg3
}
VCAMIO = 18

fd = os.open("/dev/mem", os.O_RDWR | os.O_SYNC)
top = mmap.mmap(fd, 0x1000, offset=TOP)
def rd(o): return struct.unpack_from("<I", top, o)[0]
def wr(o, v): struct.pack_into("<I", top, o, v)

def out(pins):
    cfg = {p: gpiod.LineSettings(direction=Direction.OUTPUT, output_value=Value.INACTIVE) for p in pins}
    return gpiod.request_lines(CHIP, consumer="camprobe", config=cfg)

class I2C:
    def __init__(self, scl, sda):
        self.scl, self.sda = scl, sda
        od = gpiod.LineSettings(direction=Direction.OUTPUT, drive=Drive.OPEN_DRAIN,
                                bias=Bias.PULL_UP, output_value=Value.ACTIVE)
        self.r = gpiod.request_lines(CHIP, consumer="camprobe-i2c", config={scl: od, sda: od})
    def s(self, p, v): self.r.set_value(p, Value.ACTIVE if v else Value.INACTIVE); time.sleep(0.00002)
    def g(self, p): return self.r.get_value(p) == Value.ACTIVE
    def start(self): self.s(self.sda, 1); self.s(self.scl, 1); self.s(self.sda, 0); self.s(self.scl, 0)
    def stop(self): self.s(self.sda, 0); self.s(self.scl, 1); self.s(self.sda, 1)
    def wbyte(self, b):
        for i in range(8):
            self.s(self.sda, (b >> (7 - i)) & 1); self.s(self.scl, 1); self.s(self.scl, 0)
        self.s(self.sda, 1); self.s(self.scl, 1); ack = not self.g(self.sda); self.s(self.scl, 0)
        return ack
    def rbyte(self, last):
        self.s(self.sda, 1); v = 0
        for i in range(8):
            self.s(self.scl, 1); v = (v << 1) | self.g(self.sda); self.s(self.scl, 0)
        self.s(self.sda, 1 if last else 0); self.s(self.scl, 1); self.s(self.scl, 0); self.s(self.sda, 1)
        return v
    def probe(self, a):
        self.start(); ack = self.wbyte(a << 1); self.stop(); return ack
    def read16(self, a, reg):
        self.start()
        if not self.wbyte(a << 1): self.stop(); return None
        self.wbyte(reg >> 8); self.wbyte(reg & 0xff)
        self.start(); self.wbyte((a << 1) | 1)
        hi = self.rbyte(False); lo = self.rbyte(True); self.stop()
        return hi << 8 | lo
    def close(self): self.r.release()

io = out([VCAMIO])
for name, c in CAMS.items():
    pins = [c["vcama"], c["vcamd"], c["rst"], c["pdn"]]
    p = out(pins)
    before = rd(c["gate_clr"] - 8)
    io.set_value(VCAMIO, Value.ACTIVE); time.sleep(0.002)
    p.set_value(c["vcama"], Value.ACTIVE); time.sleep(0.002)
    p.set_value(c["vcamd"], Value.ACTIVE); time.sleep(0.002)
    wr(c["gate_clr"], 1 << c["gate_bit"]); time.sleep(0.002)   # mclk on
    p.set_value(c["pdn"], Value.ACTIVE); p.set_value(c["rst"], Value.ACTIVE); time.sleep(0.02)
    bus = I2C(c["scl"], c["sda"])
    acks = [a for a in range(0x08, 0x78) if bus.probe(a)]
    print(name, "cfg %08x -> %08x" % (before, rd(c["gate_clr"] - 8)), "acks:", " ".join("%02x" % a for a in acks))
    for a in acks:
        if a < 0x50 or a > 0x57:   # skip eeproms (calibration data, not read)
            print("  %02x id[0x0000]=%s" % (a, "%04x" % v if (v := bus.read16(a, 0)) is not None else "nak"))
    bus.close()
    p.set_value(c["rst"], Value.INACTIVE); p.set_value(c["pdn"], Value.INACTIVE)
    wr(c["gate_clr"] - 4, 1 << c["gate_bit"])   # mclk off (set = gate)
    p.set_value(c["vcamd"], Value.INACTIVE); p.set_value(c["vcama"], Value.INACTIVE)
    io.set_value(VCAMIO, Value.INACTIVE)
    p.release()
io.release()
