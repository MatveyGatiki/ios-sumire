"""Local tests of the lab log reader. No device or dyld cache needed."""
import importlib.util
from pathlib import Path
import unittest


def module(stem):
    spec = importlib.util.spec_from_file_location(stem, Path(__file__).with_name(stem + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


lab = module("sumire-ui-lab")
stacks = module("ui-stack")


class LabTest(unittest.TestCase):
    def test_v71_public_status_does_not_cross_processes(self):
        data = """Sumire v71: scratch 16 MiB
Sumire zlib packed=8320145 expanded=38883365
Sumire v70 USB ready bytes=123781120 code=97695aad
Sumire v70 request app=2 service=1 kind=0 err=0
V70 access app=2 state=3
V71 access app=2 begin
OP2 GPU user: V71 access app=4 state=3
Sumire v71 request app=2 service=1 kind=0 err=34
V71 access app=4 state=8
V71 access app=5 state=1
V71 access app=2 state=0 extra
V71 stock slot=1 state=1
"""
        rows = list(lab.hud_report(data))
        self.assertIn("V71 stock expanded bytes=38883365 wire=8320145", rows)
        self.assertIn("V71 stock Music state=installed", rows)
        self.assertFalse(any(x.startswith("V70") or "USB" in x for x in rows))
        self.assertEqual([x for x in rows if " access " in x or " request " in x], [
            "V71 access MobileSlideShow begin", "V71 access SpringBoard authorized",
            "V71 request MobileSlideShow from=tccd metadata errno=34"])
        for start in ("V71 plugin=48 loaded", "V71 home begin", "Sumire v71: display lab",
                      "OP2 GPU user: V71 stock pending", "V71 access app=2 state=1"):
            self.assertIn("V71 access MobileSlideShow denied",
                          list(lab.hud_report(start + "\nV71 access app=2 state=2\n")))

    def test_v71_trial_and_bounds(self):
        valid = [(105, 0, 4), (105, 13, 0), (106, 0, 1), (107, 0, 1), (108, 0, 0),
                 (109, 0, 1), (110, -50, 0), (111, 0, 1)]
        invalid = [(105, 0, 8), (105, 1, 4), (105, -1, 0), (105, 256, 0), (106, 0, 0),
                   (106, 1, 0), (110, -50, 1), (111, 0, 2), (112, 0, 0)]
        lines = "\n".join(f"Sumire tone tick={i} step={i} status={s} value={v}" for i, s, v in valid + invalid)
        report = [x for x in lab.hud_report("Sumire v71: display lab\n" + lines) if " tone " in x]
        self.assertEqual(len(report), len(valid))
        self.assertIn("V71 tone photo_dirs_created status=0 value=4 tick=105", report)
        self.assertIn("V71 tone photo_dirs_created status=13 value=0 tick=105", report)
        self.assertIn("V71 tone stereo_layout status=-50 value=0 tick=110", report)
        self.assertIn("V71 tone actual_rate_48k status=0 value=1 tick=111", report)
        self.assertEqual(list(lab.audioqueue_report(lines, 70)), [])

    def test_v71_hal_reads_are_not_pcm(self):
        marker = "Sumire tone tick=26 step=106 status=0 value=1\n"
        hal = "".join(f"Sumire HAL tick={n} event={n} value=1\n" for n in range(21, 31))
        invalid = """Sumire HAL tick=0 event=21 value=1
Sumire HAL tick=18446744073709551616 event=30 value=1
Sumire HAL tick=4 event=31 value=1
Sumire HAL tick=4 event=26 value=0
Sumire HAL tick=4 event=26 value=2
Sumire HAL tick=4 event=26 value=1 extra
"""
        rows = list(lab.hud_report("Sumire v71: display lab\n" + marker + hal + invalid))
        props = [x for x in rows if " HAL " in x]
        self.assertEqual(len(props), 10)
        self.assertIn("V71 HAL property=selector_class relative_to_probe=before tick=21", props)
        self.assertIn("V71 HAL property=source relative_to_probe=unknown tick=26", props)
        self.assertIn("V71 HAL property=layout relative_to_probe=after tick=30", props)
        self.assertFalse(any("PCM" in x or "rendered" in x for x in rows))
        for prefix in ("", marker + marker, marker.replace("value=1", "value=0")):
            self.assertEqual(sum("=unknown" in x for x in lab.endpoint_report(prefix + hal, 71)), 10)
        base = "Sumire HAL tick=17 event=4 value=200\n"
        self.assertEqual(list(lab.endpoint_report(base * 95, 71)), [])
        self.assertEqual(list(lab.endpoint_report(base * 96 + hal, 71)), ["V71 HAL log_limit=96"])

    def test_remote_io(self):
        records = [(66,0,1), (67,0,1), (68,0,1), (69,0,1), (70,0,1), (71,0,1), (72,0,1),
                   (73,0,1), (74,-10879,0), (75,0,1), (76,0,1), (77,0,0), (78,0,0), (79,0,0),
                   (80,0,24), (81,0,12288), (82,0,0), (83,0,0)]
        bad = [(58,0,0), (64,0,1), (66,1,1), (77,0,1), (79,0,1), (80,0,480001), (84,0,0)]
        data = "Sumire v69: display lab\n" + "\n".join(
            f"Sumire tone tick={k} step={k} status={s} value={v}" for k,s,v in records + bad)
        report = [r for r in lab.hud_report(data) if r.startswith("V69 tone ")]
        self.assertEqual(len(report), len(records))
        self.assertIn("V69 tone remote_op2 status=-10879 value=0 tick=74", report)
        self.assertIn("V69 tone remote_frames status=0 value=12288 tick=81", report)
        self.assertIn("V69 tone remote_nonzero status=0 value=0 tick=83", report)

    def test_complete_v70(self):
        data = """Sumire v70: display lab
Sumire v70 USB ready bytes=123781120 code=97695aad
Sumire v70 USB finished=123781120 rc=0 ms=18890
Sumire v70 groups=3721 pieces=119054 verified
Sumire v70 full ready pages=75938 groups=3721 bytes=123781120
Sumire audio: validated 75938 root blocks in RAM
Sumire v70 cache hit=0 miss=2
Sumire v70 cache hit=456 miss=123
OP2 GPU user: V70 stock slot=1 state=1
Sumire stock active=35
Sumire stock file actor=35 item=30 write=0 err=0
Sumire v70 request app=0 service=1 kind=0 err=34
V70 access app=1 begin
OP2 GPU user: V70 access app=1 state=0
V70 access app=2 state=3
V70 access app=4 state=0
V70 access app=2 state=9
V70 access app=3 state=3 extra
"""
        report = list(lab.hud_report(data))
        for row in ("V70 full verified pages=75938 groups=3721", "V70 USB received=123781120 errno=0 ms=18890",
                    "V70 cache hits=456 misses=123", "V70 process PhotosWidget open_seen",
                    "V70 request Contacts from=tccd metadata errno=34", "V70 access MobileSlideShow authorized",
                    "V70 access Contacts undetermined", "V70 stock Music state=installed",
                    "V70 file PhotosWidget photos_info write=0 err=0 samples=1"):
            self.assertIn(row,report)
        self.assertEqual(sum(r.startswith("V70 access") for r in report),3)
        lines=data.splitlines()
        for variant in [data.replace("rc=0","rc=5"),data.replace("finished=123781120","finished=1"),
                        data.replace("97695aad","97695aab"),data.replace("pieces=119054","pieces=119053"),
                        data+"Sumire v70 full rejected rc=5 fallback=13\n",
                        "\n".join(reversed(lines))]+["\n".join(lines[:k]+lines[k+1:]) for k in range(1,6)]:
            self.assertFalse(any(r.startswith("V70 full verified") for r in lab.full_report(variant)))

    def test_embedded_v70(self):
        data = """Sumire v70: scratch 16 MiB
Sumire v70 USB ready bytes=123781120 code=97695aad
Sumire v70 USB finished=512 rc=5 ms=4501
Sumire v70 full rejected rc=5 fallback=13
Sumire zlib packed=8318512 expanded=38883365
Sumire audio: validated 9410 root blocks in RAM
"""
        report = list(lab.hud_report(data))
        self.assertIn("V70 embedded verified pages=9410",report)
        self.assertIn("V70 stock expanded bytes=38883365 wire=8318512",report)
        self.assertIn("V70 full rejected errno=5",report)
        self.assertNotIn("V70 full verified pages=75938 groups=3721",report)

    def test_route_v70(self):
        rows = list(enumerate([0,0,1,0,48000,2,0,0,1,1,44100,2,0,0,1,0,48000,2,0,48000,0],84))
        rows += [(84,2),(89,129),(103,384001),(104,1),(105,0)]
        data = "Sumire v70: display lab\n" + "\n".join(
            f"Sumire tone tick={i} step={i} status={-1 if i==104 else 0} value={v}" for i,v in rows)
        result=[r for r in lab.hud_report(data) if r.startswith("V70 tone ")]
        self.assertEqual(len(result),21)
        self.assertIn("V70 tone remote_active_unit status=0 value=1 tick=93",result)
        self.assertIn("V70 tone remote_stopped_channels status=0 value=2 tick=101",result)
        self.assertIn("V70 tone remote_session_rate status=0 value=48000 tick=103",result)
        self.assertFalse(any("remote_active_unit" in r for r in lab.hud_report(data.replace("v70","v69"))))

    def test_services_v69(self):
        data = """Sumire v69: display lab
Sumire zlib packed=8317851 expanded=38879233
Sumire zlib packed=7130780 expanded=31520141
V69 stock slot=14 state=1
OP2 GPU user: V69 stock slot=22 state=1
V62 registration app=9 found=1 abi=1 installed=1 placeholder=0 prohibited=0 bundle=1 container=1
Sumire apps id=2 contacts=1 reminders=0 contactsd=1 dataaccessd=0 accountsd=1 medialibraryd=1
Sumire apps id=3 contacts=0 reminders=1 contactsd=1 dataaccessd=1 accountsd=1 medialibraryd=0
Sumire stock active=18
Sumire stock active=34
Sumire stock active=35
Sumire stock file actor=19 item=13 write=1 err=2
Sumire stock file actor=18 item=27 write=0 err=0
Sumire stock file actor=34 item=28 write=0 err=1
Sumire stock file actor=35 item=8 write=0 err=0
Sumire photofs app=3 item=8 op=2 err=2
Sumire photofs app=7 item=13 op=3 err=0
Sumire photofs app=8 item=9 op=2 err=0
OP2 GPU user: V69 library unsupported=3 Reminders
V69 library unsupported=4 NotInTheList
V69 library unsupported=2 Reminders extra
Sumire tvthrow tick=4000 slide=1000 code=0 n=1 bt: 180001100
Sumire tvabort tick=4000 slide=1000 pc=180001000 lr=180001004 bt: 180001100
"""
        report = list(lab.hud_report(data))
        self.assertIn("V69 stock expanded bytes=38879233 wire=8317851", report)
        self.assertNotIn("V69 stock expanded bytes=31520141 wire=7130780", report)
        self.assertIn("V69 stock Home state=installed", report)
        self.assertIn("V69 stock Compass state=installed", report)
        self.assertIn("V69 registration Compass installed=1 placeholder=0 prohibited=0 bundle=1 container=1", report)
        self.assertIn("V69 app samples=2 contacts=1 reminders=1 contactsd=2 dataaccessd=1 accountsd=2 medialibraryd=1",report)
        self.assertIn("V69 file contactsd address_book write=1 err=2 samples=1",report)
        self.assertIn("V69 file dataaccessd address_journal write=0 err=0 samples=1",report)
        self.assertIn("V69 filesystem Contacts AddressBook.sqlitedb stat errno=2",report)
        self.assertIn("V69 filesystem Reminders Calendar.sqlitedb mkdir errno=0",report)
        self.assertIn("V69 Metal Reminders unsupported=filters",report)
        self.assertIn("V69 AppleTV abort stacks=1",report)
        for label, n in (("process",2),("file",2),("filesystem",2),("Metal",1)):
            self.assertEqual(n, sum(row.startswith(f"V69 {label} ") for row in report))

    def test_verified_signal(self):
        f = stacks.fault_stacks
        trace = "Sumire fault k=8 pid=169 sig=11 tick=40 slide=1000 pc=180001200 lr=180001010 bt: 180001014\n"
        data = ("Sumire stack SpringBoard[10] slide=1000 threads=1\n"
                "POSTSIG_FATAL: pid=169[Contacts] pc=0x180001200 lr=0x180001010 sp=0x1 x0=0x0 x1=0x0 x16=0x7\n"
                + trace +
                "PROC_EXIT: pid=169[Contacts] rv=0xb (sig 11, exit 0) reason_ns=2 code=0xb\n"
                "PROC_EXIT_CRASH: pid=169[Contacts] pc=0x180001200 lr=0x180001010 sp=0x1 x0=0x0 x1=0x0 x16=0x7\n")
        self.assertEqual(list(f(data,"Contacts")),
            ["Sumire stack Contacts slide=1000 threads=1",
             "Sumire stack Contacts signal=11 pc=180001200 lr=180001010 bt: 180001014"])
        self.assertIn("V69 fault Contacts signal=11 frames=3",
                      list(lab.hud_report("Sumire v69: display lab\n" + data)))
        self.assertEqual(len(list(f(data.replace(trace,"")))),2)
        self.assertEqual(list(f(data,"Reminders")),[])
        self.assertEqual(len(list(f(data.replace("sig=11","sig=10").replace("sig 11","sig 10")
                                    .replace("rv=0xb","rv=0xa")))),2)
        for bad in (data + data, data + "Sumire stack searchd[3] slide=0 threads=1\n",
                    data.replace("pid=169","pid=168",1), data.replace("Contacts","Reminders",1),
                    data.replace(" k=8 "," k=9 "), data.replace("rv=0xb","rv=0x6"),
                    data.replace("0x180001010","0x180001014",1),
                    data.replace("180001014","100002010"),data.replace("180001014","180001015"),
                    data.replace("slide=1000","slide=1"),data.replace("PROC_EXIT_CRASH","partial"),
                    data.replace("tick=40","tick=18446744073709551616"),data.replace(trace,trace+trace)):
            self.assertFalse(list(f(bad)),bad)

    def test_early_catalog_and_direct_output(self):
        data = """Sumire v68: display lab
Sumire zlib packed=7130780 expanded=31520141
Sumire catalog step=7 err=0 saved=1
Sumire catalog step=6 err=17 saved=0
Sumire catalog step=7 err=17 saved=1
Sumire catalog step=2 err=0 saved=0
Sumire stock active=13
Sumire stock active=18
Sumire stock file actor=0 item=9 write=0 err=2
Sumire stock file actor=17 item=8 write=0 err=0
OP2 GPU user: V68 stock slot=23 state=1
V68 stock slot=18 state=4
V68 stock slot=25 state=2
V68 stock native=0 slot=23
V68 stock refresh=1 needed=3
V68 stock open accepted
Sumire tone tick=100 step=65 status=12 value=0
Sumire tone tick=101 step=53 status=0 value=1
Sumire tone tick=102 step=58 status=-50 value=0
Sumire tone tick=103 step=59 status=0 value=30
Sumire tone tick=104 step=60 status=0 value=16000
Sumire tone tick=105 step=61 status=0 value=0
Sumire tone tick=106 step=62 status=0 value=1
Sumire tone tick=107 step=63 status=0 value=0
Sumire tone tick=108 step=64 status=0 value=9588
Sumire tone tick=109 step=64 status=0 value=480001
Sumire tone tick=110 step=65 status=1 value=1
Sumire tone tick=111 step=66 status=0 value=1
"""
        report = list(lab.hud_report(data))
        self.assertIn("V68 catalog step=7 errno=0 saved=1",report)
        self.assertEqual(2,sum(s.startswith("V68 catalog") for s in report))
        self.assertIn("V68 stock expanded bytes=31520141 wire=7130780", report)
        self.assertIn("V68 stock Calculator state=installed",report)
        self.assertIn("V68 stock Contacts state=unregistered",report)
        self.assertIn("V68 stock Calculator native=placed", report)
        self.assertIn("V68 stock open accepted", report)
        self.assertIn("V68 process FaceTime open_seen",report)
        self.assertIn("V68 file lsd catalog write=0 err=2 samples=1",report)
        self.assertIn("V68 file Fitness stocks_info write=0 err=0 samples=1",report)
        self.assertEqual(8,sum(s.startswith("V68 tone ") for s in report))
        self.assertIn("V68 tone direct_nonzero status=0 value=9588 tick=108",report)
        self.assertIn("V68 tone media_schema status=12 value=0 tick=100",report)
        self.assertFalse(any("refresh=" in s or s.startswith("V67") for s in report))

    def test_system_catalog_refresh(self):
        data = """Sumire v67: display lab
OP2 GPU user: V67 stock refresh begin
V67 stock refresh=1 needed=3
V67 stock refresh=2 needed=0
V67 stock refresh=0 needed=7
V67 stock slot=23 before=4 after=1
V67 stock slot=18 before=4 after=4
V67 stock slot=25 before=4 after=1
V67 stock native=1 slot=23
V67 stock native=0 slot=00
V67 stock open unavailable
Sumire stock active=2
Sumire stock active=11
Sumire stock file actor=0 item=9 write=0 err=0
Sumire stock file actor=0 item=9 write=0 err=0
Sumire stock file actor=9 item=3 write=1 err=2
Sumire stock file actor=9 item=13 write=0 err=0
Sumire stock file actor=9 item=1 write=1 err=2 extra
Sumire tone tick=600 step=48 status=0 value=1
Sumire tone tick=601 step=49 status=0 value=32
Sumire tone tick=602 step=50 status=0 value=2
Sumire tone tick=603 step=51 status=0 value=1
Sumire tone tick=604 step=52 status=0 value=0
Sumire tone tick=605 step=52 status=0 value=33
Sumire tone tick=606 step=50 status=-50 value=1
Sumire tone tick=607 step=53 status=0 value=0
"""
        report = list(lab.hud_report(data))
        self.assertIn("V67 stock refresh=accepted needed=3", report)
        self.assertIn("V67 stock Calculator before=unregistered after=installed", report)
        self.assertIn("V67 stock Contacts before=unregistered after=unregistered", report)
        self.assertIn("V67 stock Calculator native=existing", report)
        self.assertEqual(6, sum(s.startswith("V67 stock ") for s in report))
        self.assertIn("V67 process Calculator open_seen", report)
        self.assertIn("V67 file lsd catalog write=0 err=0 samples=2", report)
        self.assertIn("V67 file itunescloudd media_store write=1 err=2 samples=1", report)
        self.assertEqual(2, sum(s.startswith("V67 file ") for s in report))
        self.assertIn("V67 tone default_transport status=0 value=virtual tick=602", report)
        self.assertIn("V67 tone default_plugin status=0 value=VirtualAudio tick=603", report)
        self.assertEqual(5, sum(s.startswith("V67 tone ") for s in report))
        self.assertEqual([], list(lab.audioqueue_report(data, 66)))

    def test_v66_native_and_hal(self):
        data = """Sumire v66: display lab
OP2 GPU user: V66 stock app=0 stage=4
V66 stock app=1 stage=5
V66 stock app=3 stage=7
V62 registration app=3 found=1 abi=1 installed=1 placeholder=0 prohibited=0 bundle=1 container=0
V66 stock camera=4
V66 stock native=0
V66 stock open accepted
V66 stock open accepted bad
V66 home placed=21 existing=3 missing=0 artwork=0 refused=0 rollback=0
Sumire tone tick=111 step=37 status=0 value=1
Sumire tone tick=123 step=42 status=0 value=2
Sumire tone tick=124 step=43 status=0 value=2
Sumire tone tick=125 step=44 status=0 value=1
Sumire tone tick=126 step=44 status=-50 value=2
Sumire tone tick=127 step=47 status=0 value=0
Sumire tone tick=128 step=48 status=0 value=1
"""
        report = list(lab.hud_report(data))
        self.assertIn("V66 stock Calculator submitted", report)
        self.assertIn("V66 stock Contacts denied", report)
        self.assertIn("V66 stock native placed", report)
        self.assertIn("V66 stock camera unavailable", report)
        self.assertIn("V66 registration Calculator installed=1 placeholder=0 prohibited=0 bundle=1 container=0", report)
        self.assertEqual(5, sum(line.startswith("V66 stock ") for line in report))
        self.assertIn("V66 tone transport status=0 value=virtual tick=124", report)
        self.assertIn("V66 tone queue_plugin status=0 value=VirtualAudio tick=125", report)
        self.assertEqual(4, sum(line.startswith("V66 tone ") for line in report))
        self.assertFalse(list(lab.audioqueue_report(data, 64)))

    def test_v64_resume_respects_version_and_missing_placement(self):
        data = """Sumire v64: display lab
OP2 GPU user: V64 home asleep
OP2 GPU user: V64 home timeout
V62 registration app=2 found=1 abi=1 installed=1 placeholder=0 prohibited=0 bundle=1 container=0
OP2 GPU user: V64 home awake
V64 home awake unrelated
Sumire tone tick=125 step=34 status=0 value=3
"""
        report = list(lab.hud_report(data))
        self.assertEqual(["V64 home asleep", "V64 home awake"],
                         [s for s in report if s.startswith("V64 home ")])
        self.assertIn("V64 registration Camera installed=1 placeholder=0 prohibited=0 bundle=1 container=0", report)
        self.assertIn("V64 tone before_device status=0 value=other tick=125", report)
        old = list(lab.hud_report(data.replace("64", "63")))
        self.assertIn("V63 home timeout", old)
        self.assertFalse(any("Camera" in s or "awake" in s or "asleep" in s for s in old))

    def test_v63_classifies_route_without_printing_identifiers(self):
        data = """Sumire v63: display lab
OP2 GPU user: V63 home placed=24 existing=0 missing=0 artwork=0 refused=0 rollback=0
V62 registration app=0 found=1 abi=1 installed=1 placeholder=0 prohibited=0 bundle=1 container=0
Sumire tone tick=125 step=34 status=0 value=3
Sumire tone tick=126 step=35 status=0 value=1
Sumire tone tick=127 step=36 status=-50 value=2
Sumire tone tick=128 step=35 status=0 value=4
Sumire tone tick=129 step=35 status=0 value=2 extra
"""
        report = list(lab.hud_report(data))
        self.assertIn("V63 home placed=24 existing=0 missing=0 artwork=0 refused=0 rollback=0", report)
        self.assertIn("V63 registration MobileSlideShow installed=1 placeholder=0 prohibited=0 bundle=1 container=0", report)
        self.assertIn("V63 tone before_device status=0 value=other tick=125", report)
        self.assertIn("V63 tone live_device status=0 value=OP2NullAudio tick=126", report)
        self.assertEqual(2, sum(line.startswith("V63 tone ") for line in report))
        self.assertEqual([], list(lab.audioqueue_report(data, 62)))

    def test_v62_start_error_keeps_preflight_and_status(self):
        data = """Sumire v62: display lab
Sumire tone tick=4 step=26 status=0 value=48000
Sumire tone tick=5 step=28 status=0 value=0
Sumire tone tick=6 step=10 status=-1 value=0
Sumire tone tick=7 step=30 status=-50 value=0
Sumire tone tick=8 step=33 status=0 value=48000
Sumire tone tick=9 step=31 status=0 value=131
Sumire tone tick=10 step=34 status=0 value=0
"""
        report = list(lab.hud_report(data))
        self.assertIn("V62 tone before_device_rate status=0 value=48000 tick=4", report)
        self.assertIn("V62 tone before_outputs status=0 value=0 tick=5", report)
        self.assertIn("V62 tone start status=-1 value=0 tick=6", report)
        self.assertIn("V62 tone failed_device_rate status=-50 value=0 tick=7", report)
        self.assertIn("V62 tone failed_rate status=0 value=48000 tick=8", report)
        self.assertFalse(any("tick=9" in x or "tick=10" in x for x in report))
        self.assertEqual(list(lab.audioqueue_report(data, 61)), ["V61 tone start status=-1 value=0 tick=6"])

    def test_v62_home_registration_does_not_imply_placement(self):
        data = """OP2 GPU user: V62 registration app=0 found=1 abi=1 installed=1 placeholder=0 prohibited=0 bundle=1 container=0
V62 registration app=1 found=1 abi=0 installed=0 placeholder=0 prohibited=0 bundle=0 container=0
V62 registration app=0 found=0 abi=1 installed=1 placeholder=0 prohibited=0 bundle=1 container=1
V62 home slot=24 status=3
V62 home slot=25 status=2
V62 home placed=21 existing=2 missing=0 artwork=1 refused=0 rollback=0
V62 home placed=24 existing=2 missing=0 artwork=1 refused=0 rollback=0
V62 home exception=42
V62 home slot=1 status=2 private
"""
        self.assertEqual(list(lab.home_report(data)), [
            "V62 registration MobileSlideShow installed=1 placeholder=0 prohibited=0 bundle=1 container=0",
            "V62 registration Preferences found=1 status=unknown",
            "V62 home slot=24 failure=artwork",
            "V62 home placed=21 existing=2 missing=0 artwork=1 refused=0 rollback=0"])
        self.assertIn("V62 home slot=24 failure=artwork", list(lab.hud_report(data)))

    def test_v61_route_and_rendered_signal_are_independent(self):
        lines = """Sumire v61: display lab
OP2 GPU user: V60 tone waiting
OP2 GPU user: V60 tone spawn=0
Sumire tone tick=1 step=20 status=0 value=1
Sumire tone tick=2 step=21 status=-50 value=0
Sumire tone tick=3 step=22 status=0 value=44100
Sumire tone tick=4 step=23 status=0 value=2
Sumire tone tick=5 step=24 status=0 value=0
Sumire tone tick=6 step=25 status=0 value=44100
Sumire metacheck app=0 from=1 match=1
Sumire rendered tick=8 frames=120 active=121 dropped=0
Sumire metacheck app=0 from=1 match=0 extra
"""
        report = list(lab.hud_report(lines))
        self.assertEqual(report[:2], ["V61 tone waiting", "V61 tone spawn=0"])
        self.assertIn("V61 tone select_device status=-50 value=0 tick=2", report)
        self.assertIn("V61 tone live_outputs status=0 value=0 tick=5", report)
        self.assertEqual(report[-1], "V61 metadata_digest MobileSlideShow from=tccd match=1 x1")
        self.assertFalse(any("rendered" in row for row in report))
        self.assertFalse(list(lab.audioqueue_report(lines.replace("Sumire metacheck", "skip"), 60)))
        valid = lines.replace("active=121", "active=81")
        self.assertIn("V61 rendered total=120 active=81 dropped=0 tick=8", list(lab.hud_report(valid)))


    def test_v60_widget_and_app_metadata_are_distinct(self):
        serial = """Sumire metasize app=0 from=1 match=1
Sumire metasize app=3 from=1 match=0
Sumire metasize app=3 from=1 match=0 path=unexpected
Sumire metacopy app=3 from=1 state=3 err=0
Sumire widgetthrow tick=132 slide=4000 code=0 n=1 bt: 180004000
Sumire widgetabort tick=132 slide=4000 pc=84 lr=f7 bt: 84 42
"""
        self.assertEqual(list(lab.hud_report(serial)), [
            "V60 copy PhotosWidget from=tccd full errno=0 x1",
            "V60 metadata_length MobileSlideShow from=tccd match=1 x1",
            "V60 metadata_length PhotosWidget from=tccd match=0 x1",
            "V60 PhotosWidget throw tick=132 code=0 reported=1",
            "V60 PhotosWidget abort stacks=1"])
        self.assertEqual(len(list(stacks._throws(serial, "widget", "PhotosWidget"))), 2)
        mixed = serial.replace("widgetabort", "photoabort")
        self.assertFalse(list(stacks._throws(mixed, "widget", "PhotosWidget")))

    def test_v60_gate_does_not_establish_audio(self):
        serial = """Sumire v60: scratch 16 MiB, limit 192 MiB in RAM
OP2 GPU user: V60 tone waiting
Sumire tone due=1200
Sumire tone due=18446744073709551616
OP2 GPU user: V60 tone spawn=0
OP2 GPU user: V60 tone exit=142
OP2 GPU user: V60 tone gate=99 mobile=0
Sumire tone tick=1220 step=1 status=0 value=0
"""
        self.assertEqual(list(lab.hud_report(serial)), [
            "V60 tone due=1200", "V60 tone waiting", "V60 tone spawn=0", "V60 tone exit=142",
            "V60 tone launch status=0 value=0 tick=1220"])
        self.assertEqual(list(lab.pcm_report(serial)), [])

    def test_v59_calibration_is_not_case_temperature(self):
        serial = """Sumire TSENS two_point=1 valid=16 peak=10 max_c=75 throttled=1
Sumire TSENS two_point=0 valid=16 peak=16 max_c=75 throttled=1
Sumire TSENS two_point=0 valid=0 peak=-1 max_c=-1000 throttled=0
Sumire TSENS two_point=1 valid=17 peak=8 max_c=47 throttled=0
Sumire TSENS two_point=0 valid=15 peak=3 max_c=54 throttled=0
Sumire photoquery app=0 from=1 op=1 err=2
Sumire tone tick=10 step=3 status=0 value=1
"""
        self.assertEqual(list(lab.hud_report(serial)), [
            "V59 TSENS two_point valid=16 hottest=10 soc_c=75 limited=1",
            "V59 TSENS no valid reading",
            "V59 TSENS defaults valid=15 hottest=3 soc_c=54 limited=0",
            "V59 lookup MobileSlideShow from=tccd identity errno=2",
            "V59 tone activate status=0 value=1 tick=10"])

    def test_v59_read_is_distinct_from_launch(self):
        serial = """Sumire servicepage id=1
OP2 GPU user: V59 tone spawn=13
OP2 GPU user: V59 tone exit=0 bad
Sumire photoquery app=1 from=0 op=3 err=2 path
Sumire PCM tick=90 flags=1 frames=0 nonzero=0
"""
        self.assertEqual(list(lab.hud_report(serial)), ["V59 page tone_binary", "V59 tone spawn=13"])
        self.assertEqual(list(lab.audioqueue_report(serial)), [])

    def test_tone_partial_queue_not_physical_output(self):
        serial = """Sumire tone tick=11 step=3 status=0 value=1
Sumire tone tick=12 step=4 status=0 value=0
Sumire tone tick=13 step=10 status=-50 value=0
Sumire tone tick=14 step=11 status=-2 value=4294967295
Sumire tone tick=15 step=13 status=0 value=6
Sumire tone tick=16 step=13 status=0 value=7
Sumire tone tick=17 step=1 status=2147483648 value=0
Sumire tone tick=18 step=7 status=0 value=1 tail
Sumire tone tick=0 step=1 status=0 value=0
Sumire tone tick=18446744073709551616 step=1 status=0 value=0
Sumire tone tick=20 step=17 status=-1 value=0
"""
        self.assertEqual(list(lab.hud_report(serial)), [
            "V58 tone activate status=0 value=1 tick=11",
            "V58 tone outputs status=0 value=0 tick=12",
            "V58 tone start status=-50 value=0 tick=13",
            "V58 tone clock_100ms status=-2 value=invalid tick=14",
            "V58 tone returned status=0 value=6 tick=15",
            "V58 tone exception status=-1 value=0 tick=20"])
        self.assertEqual(list(lab.pcm_report(serial)), [])

    def test_v58_copy_and_path_errors_are_not_access_decisions(self):
        serial = """Sumire scratch reserved_mib=16 cap_mib=192
Sumire metacopy app=0 from=1 state=2 err=34
Sumire metacopy app=0 from=1 state=3 err=0
Sumire photofs app=0 item=2 op=2 err=0
Sumire photofs app=1 item=4 op=0 err=2
Sumire photofs app=1 item=4 op=0 err=2 path=unexpected
Sumire photofs app=3 item=1 op=3 err=1
Sumire metacopy app=2 from=3 state=3 err=0
Sumire photostate id=1 photos=1 settings=0 assetsd=0 tccd=1
"""
        self.assertEqual(list(lab.hud_report(serial)), [
            "V58 copy MobileSlideShow from=tccd size errno=34 x1",
            "V58 copy MobileSlideShow from=tccd full errno=0 x1",
            "V58 filesystem MobileSlideShow PhotoData stat errno=0",
            "V58 filesystem assetsd Photos.sqlite open errno=2",
            "V58 samples=1 photos=1 settings=0 assetsd=0 tccd=1"])

    def test_media_exception_requires_matching_abort(self):
        thrown = "Sumire mediathrow tick=132 slide=4000 code=0 n=1 bt: 180004000\n"
        crash = "Sumire mediaabort tick=132 slide=4000 pc=84 lr=f7 bt: 84 42\n"
        self.assertFalse(list(stacks._throws(thrown+crash.replace("media", "photo"), "media", "mediaserverd")))
        pair = thrown + crash
        self.assertEqual(len(list(stacks._throws(pair, "media", "mediaserverd"))), 2)
        self.assertEqual(list(lab.hud_report(pair)), [
            "V58 mediaserverd throw tick=132 code=0 reported=1", "V58 mediaserverd abort stacks=1"])

    def test_v57_memory_pressure_is_distinct_from_full_storage(self):
        serial = """Sumire scratch reserved_mib=16 cap_mib=192
Sumire scratch reserved_mib=32 cap_mib=192
Sumire scratch reserved_mib=194 cap_mib=192
Sumire volatile: grow refused reserved_mib=32
Sumire PCM tick=220 flags=1 frames=0 nonzero=0
Sumire photostate id=1 photos=1 settings=0 assetsd=0 tccd=1
180.2 memorystatus: killing_top_process pid 26 [mediaserverd] (vm-pageshortage 14)
memorystatus: killing process 26 [mediaserverd] in high band ? (14)
181.0 memorystatus: killing_idle_process pid 92 [tccd] (vm-pageshortage 0)
"""
        self.assertEqual(list(lab.hud_report(serial)), ["V57 samples=1 photos=1 settings=0 assetsd=0 tccd=1"])
        self.assertEqual(list(lab.trial_report(serial)), [
            "scratch reserved_mib=32 cap_mib=192", "scratch allocation refused x1", "volatile ENOSPC x1",
            "memory shortage victims=2 mediaserverd=1 mediaremoted=0 tccd=1 assetsd=0"])

    def test_pcm_windows_only_prove_delivery_to_hal(self):
        serial = """Sumire photojob state=0 request=0
Sumire PCM tick=1 flags=1 frames=0 nonzero=0
Sumire PCM tick=2 flags=15 frames=512 nonzero=0
Sumire PCM tick=3 flags=399 frames=96000 nonzero=70000
Sumire PCM tick=4 flags=415 frames=0 nonzero=0
OP2 GPU user: V54 wallpaper event=12 value=1
Sumire photostate id=2 photos=1 settings=0 assetsd=1 tccd=1
"""
        self.assertEqual(list(lab.pcm_report(serial.replace("\n", "\r\n"))), [
            "V56 PCM seen=ready,will,start,write,stop,left_s16,right_s16",
            "V56 PCM windows=4 sampled_frames=96512 nonzero=70000 active_windows=1",
            "V56 PCM first_active_report_tick=3"])
        self.assertEqual(list(lab.hud_report(serial)), [
            "V56 assetsd profile=unspecified request=0", "V56 samples=1 photos=1 settings=0 assetsd=1 tccd=1",
            "V54 wallpaper controller=1"])

    def test_pcm_missing_malformed_and_silent(self):
        noise = """Sumire PCM tick=1 flags=8 frames=2 nonzero=1
Sumire PCM tick=2 flags=1 frames=2 nonzero=1
Sumire PCM tick=3 flags=9 frames=2 nonzero=3
Sumire PCM tick=4 flags=9 frames=2880001 nonzero=0
Sumire PCM tick=5 flags=1025 frames=0 nonzero=0
Sumire PCM tick=6 flags=129 frames=0 nonzero=0
Sumire PCM tick=7 flags=9 frames=10 nonzero=9 tail
Sumire PCM tick=18446744073709551616 flags=9 frames=10 nonzero=9
"""
        self.assertEqual(list(lab.pcm_report(noise)), [])
        self.assertEqual(list(lab.hud_report("Sumire v55: display lab\n" + noise +
                         "Sumire photojob state=2 request=0\n")), ["V55 assetsd profile=enabled request=0"])
        silence = "Sumire PCM tick=8 flags=9 frames=8000 nonzero=0\n"
        self.assertEqual(list(lab.pcm_report(noise+silence)), [
            "V56 PCM seen=ready,write", "V56 PCM windows=1 sampled_frames=8000 nonzero=0 active_windows=0"])

    def test_v55_kernel_and_v54_settings(self):
        serial = """Sumire photojob state=1 request=1
Sumire audio: volatile profile stage=4 error=28 residual=0 verified=0
Sumire metadata app=0 from=1 state=2
Sumire metadata app=0 from=1 state=3
Sumire metadata app=0 from=1 state=3
Sumire photostate id=1 photos=1 settings=0 assetsd=0 tccd=1
Sumire photoabort tick=129 slide=4000 pc=84 lr=f7 bt: 84 42
OP2 GPU user: V54 wallpaper event=12 value=1
V55 wallpaper event=11 value=2
"""
        self.assertEqual(list(lab.hud_report(serial.replace("\n", "\r\n"))), [
            "V55 assetsd profile=disabled request=1",
            "V55 metadata MobileSlideShow from=tccd short_buffer x1",
            "V55 metadata MobileSlideShow from=tccd present x2",
            "V55 samples=1 photos=1 settings=0 assetsd=0 tccd=1",
            "V54 wallpaper controller=1", "V55 MobileSlideShow abort stacks=1"])
        self.assertIn("Sumire audio: volatile profile stage=4 error=28 residual=0 verified=0",
                      list(lab.trial_report(serial)))

    def test_photo_report_bounds_and_partial_log(self):
        noise = """Sumire photojob state=2 request=1
Sumire metadata app=0 from=3 state=2
Sumire metadata app=3 from=1 state=2
Sumire metadata app=1 from=1 state=4
Sumire metadata app=1 from=1 state=3 extra
"""
        self.assertEqual(list(lab.hud_report("V54 wallpaper event=12 value=1\n" + noise)),
                         ["V54 wallpaper controller=1"])
        self.assertEqual(list(lab.hud_report(noise + "Sumire metadata app=2 from=0 state=1")),
                         ["V55 metadata assetsd from=self empty x1"])
        self.assertEqual(list(lab.hud_report("Sumire v55: display lab\nSumire photojob state=0 request=0\n"
                         "Sumire assetabort tick=129 slide=4000 pc=84 lr=f7 bt: 84 42\n")),
                         ["V55 assetsd profile=unspecified request=0", "V55 assetsd abort stacks=1"])

    def test_v54_module_read_does_not_prove_activation(self):
        lines = """Sumire v54: display lab
Sumire wallpaper read=1
Sumire wallpaper read=2
Sumire wallpaper read=9
V53 wallpaper event=12 value=1
Sumire photostate id=24 photos=1 settings=0 assetsd=0 tccd=1
Sumire photostate id=25 photos=0 settings=1 assetsd=0 tccd=1
"""
        self.assertEqual(list(lab.hud_report(lines)), [
            "V54 wallpaper pages=1,2", "V54 samples=2 photos=1 settings=1 assetsd=0 tccd=2"])
        trace = "Sumire photothrow tick=129 slide=4000 code=0 n=1 bt: 180ecb174\n"
        abort = "Sumire assetabort tick=129 slide=4000 pc=84 lr=f7 bt: 84 42\n"
        self.assertEqual(list(stacks._throws(trace + abort, "photo", "MobileSlideShow")), [])
        pair = trace + abort.replace("assetabort", "photoabort")
        self.assertEqual(list(stacks._throws(pair, "photo", "MobileSlideShow"))[-1],
                         "Sumire stack MobileSlideShow throw tick=129 bt: 180ecb174")
        log = lines + "OP2 GPU user: V54 wallpaper event=12 value=1\n" + pair + abort
        self.assertEqual(list(lab.hud_report(log))[-4:], [
            "V54 wallpaper controller=1", "V54 MobileSlideShow throw tick=129 code=0 reported=1",
            "V54 MobileSlideShow abort stacks=1", "V54 assetsd abort stacks=1"])

    def test_v53_wallpaper_outcomes_and_malformed_lines(self):
        lines = ["Sumire v53: display lab", "V52 stills button=1 hit=1 modules=8",
                 "V53 center tick=39200 end=20000 edge=4 flags=31 code=10",
                 "V53 panel end=20000 path=2 views=266 tiles=8 bars=3 fills=2 dots=4"]
        for ev, val in [(1, 3), (2, 0), (3, 19), (4, 1), (4, 2), (5, 0), (6, 2), (7, 1),
                        (8, 0), (9, 0), (10, 2), (11, 2), (80, 6), (3, 129), (4, 3),
                        (5, 1), (6, 4), (7, 2), (10, 0), (11, 4), (80, 8), (12, 0)]:
            lines.append(f"OP2 GPU user: V53 wallpaper event={ev} value={val}")
        lines.append("V53 wallpaper event=11 value=2partial")
        result = list(lab.hud_report("\r\n".join(lines)))
        self.assertEqual(result[:2], ["V53 center edge=4 flags=31 code=10 after_ms=1.00",
                                      "V53 panel path=2 views=266 tiles=8 bars=3 fills=2 dots=4"])
        self.assertEqual(result[2:], ["V53 wallpaper " + s for s in (
            "rows=3", "open=0", "stills=19", "thumbnail=1", "thumbnail=2", "select=0",
            "image=2", "preview_window=1", "cancel=0", "menu=0", "request=2", "returned=2", "error=6")])

    def test_v53_shared_tick_needs_matching_process_and_slide(self):
        trace = "Sumire sbthrow tick=120 slide=4000 code=0 n=2 bt: 180ecb174 1800a3a00\r\n"
        abort = "Sumire sbabort tick=120 slide=4000 pc=84 lr=f7 bt: 84 42\r\n"
        log = "Sumire v53: display lab\n" + trace + abort.replace("sbabort", "prefabort")
        self.assertEqual(list(stacks.springboard_throws(log)), [])
        self.assertEqual(list(stacks.preference_throws(log)), [])
        for bad in (abort.replace("120", "121"), abort.replace("4000", "8000"),
                    abort.replace("42", "42!")):
            self.assertEqual(list(stacks.springboard_throws(log + bad)), [])
        self.assertEqual(list(stacks.springboard_throws(log + abort)), [
            "Sumire stack SpringBoard slide=4000 threads=1",
            "Sumire stack SpringBoard throw tick=120 bt: 180ecb174 1800a3a00"])
        self.assertEqual(list(stacks.springboard_aborts(log + abort))[-1],
                         "Sumire stack SpringBoard abort tick=120 pc=84 lr=f7 bt: 84 42")
        self.assertEqual(list(lab.hud_report(log + abort)), [
            "V53 SpringBoard throw tick=120 code=0 reported=2",
            "V53 SpringBoard abort stacks=1", "V53 Preferences abort stacks=1"])

    def test_hud_reads_ack_before_post_log_without_counting_lost_click(self):
        log = """Sumire event id=6 key=e9 down=1 tick=1000 off=0
V48 av key=1000 route=0 abi=3 ring=500 media=500 cat=2 now=500 us=35000
Sumire HAL tick=2000 event=20 value=563
V48 hud tick=3000 key=1000 kind=3 level=1001 code=9
OP2 GPU user: V48 hud tick=20200 key=1000 kind=4 level=563 code=11
V48 hud tick=20200 key=1000 kind=4 level=563 code=11
Sumire event id=7 key=ea down=1 tick=23000 off=0
V48 hud tick=26000 key=23000 kind=3 level=1001 code=5
V48 hud tick=28000 key=24000 kind=4 level=500 code=11
V48 hud tick=22000 key=23000 kind=2 level=500 code=11
"""
        self.assertEqual(list(lab.hud_report(log.replace("\n","\r\n"))), [
            "V48 av n=1 route=0 abi=3 ring=500 media=500 cat=2 now=500 max_us=35000",
            "V48 view id=6 key=e9 source=virtual level=563 hal_match=1 ms=1.00",
            "V48 keys=2 ask=1 busy=1 view=1 ms_min_p50_max=1.00/1.00/1.00"])

    def test_center_and_preferences_own_slide(self):
        log = """V49 center tick=29200 end=10000 edge=4 flags=31 code=10
V49 center tick=1 end=10000 edge=4 flags=31 code=10
Sumire prefabort tick=51000 slide=1234 pc=84 lr=f7 bt: 84 42
Sumire prefabort tick=51001 slide=2434 pc=84 lr=f7 bt: bad-token
"""
        self.assertEqual(list(lab.hud_report(log)), ["V49 center edge=4 flags=31 code=10 after_ms=1.00",
            "V49 Preferences abort stacks=1"])
        self.assertEqual(list(stacks.preference_aborts(log)), [
            "Sumire stack Preferences slide=1234 threads=1",
            "Sumire stack Preferences abort tick=51000 pc=84 lr=f7 bt: 84 42"])

    def test_original_exception_requires_matching_abort_and_valid_text(self):
        data = """Sumire prefthrow tick=120 slide=4000 code=0 n=2 bt: 180ecb174 1800a3a00
Sumire prefabort tick=120 slide=4000 pc=84 lr=f7 bt: 84 42
"""
        self.assertEqual(list(stacks.preference_throws(data.replace("\n", "\r\n"))), [
            "Sumire stack Preferences slide=4000 threads=1",
            "Sumire stack Preferences throw tick=120 bt: 180ecb174 1800a3a00"])
        for broken in (data.replace("120","121",1), data.replace("4000","8000",1),
                       data.replace("n=2","n=3"), data.replace("code=0","code=3"),
                       data.replace("180ecb174","180ecb175"), data.replace("1800a3a00","100000000"),
                       data.replace("1800a3a00","1af000000"), data.splitlines()[0]):
            self.assertEqual(list(stacks.preference_throws(broken)), [])

    def test_v50_exact_uart_cut(self):
        frame = " 180ecb174"
        prefix = "Sumire prefthrow tick=8006159436 slide=4000 code=0 n=27 bt:"
        line = (prefix + frame*27)[:255]
        abort = "Sumire prefabort tick=8006159436 slide=4000 pc=84 lr=f7 bt: 84 42"
        data = line + abort + "\r\n"
        self.assertEqual(list(stacks.preference_throws(data)), [])
        self.assertEqual(len(list(stacks.preference_aborts(data))), 2)
        part = list(stacks.preference_throws(data, partial=True))
        self.assertEqual(len(part), 2)
        self.assertIn("partial=19/27", part[1])
        self.assertEqual(part[1].split(" bt:")[1], frame*19)
        for bad in (line[:-1] + abort, line + abort.replace("4000","5000"),
                    line.replace("180ecb174","180ecb175") + abort):
            self.assertEqual(list(stacks.preference_throws(bad, partial=True)), [])

    def test_panel_counts_only_paired_opening(self):
        data = """V50 center tick=29200 end=10000 edge=4 flags=31 code=10
V50 center tick=39200 end=20000 edge=4 flags=3 code=6
V50 panel end=20000 path=2 views=98 tiles=8 bars=2 fills=2 dots=4
V50 panel end=10000 path=2 views=98 tiles=8 bars=2 fills=3 dots=4
OP2 GPU user: V50 panel end=10000 path=1 views=99 tiles=7 bars=2 fills=2 dots=4
V50 panel end=10000 path=1 views=99 tiles=7 bars=2 fills=2 dots=4
Sumire albums id=110 assetsd=1 photolibraryd=0
Sumire albums id=111 assetsd=1 photolibraryd=1
"""
        self.assertEqual(list(lab.hud_report(data)), [
            "V50 center edge=4 flags=31 code=10 after_ms=1.00",
            "V50 center edge=4 flags=3 code=6 after_ms=1.00",
            "V50 panel path=1 views=99 tiles=7 bars=2 fills=2 dots=4",
            "V50 albums samples=2 assetsd=2 photolibraryd=1"])

    def test_v51_stills_and_panel_separate_versions(self):
        log = """V51 center tick=39200 end=20000 edge=4 flags=31 code=10
V50 panel end=20000 path=2 views=98 tiles=8 bars=2 fills=2 dots=4
V51 panel end=20000 path=2 views=99 tiles=7 bars=2 fills=1 dots=3
Sumire stills ready tick=123
OP2 GPU user: V51 stills installed
OP2 GPU user: V51 stills grid=3 count=14
V51 stills grid=3 count=300
"""
        self.assertEqual(list(lab.hud_report(log)), [
            "V51 center edge=4 flags=31 code=10 after_ms=1.00",
            "V51 panel path=2 views=99 tiles=7 bars=2 fills=1 dots=3",
            "V51 stills ready=1 installed=1", "V51 stills grid=3 count=14"])

    def test_v52_stills_routes_and_limits(self):
        log = """V52 center tick=39200 end=20000 edge=4 flags=31 code=10
V51 panel end=20000 path=2 views=98 tiles=8 bars=2 fills=2 dots=4
V52 panel end=20000 path=2 views=266 tiles=8 bars=3 fills=2 dots=4
V51 stills installed
V52 stills button=2 hit=0 modules=25
OP2 GPU user: V52 stills button=1 hit=1 modules=8
V52 stills grid=21 count=0 route=1
V52 stills grid=3 count=19 route=1
V52 stills grid=15 count=0 route=1
V52 stills grid=15 count=0 route=0
V52 stills grid=3 count=200 route=1
V52 stills grid=3 count=19 route=0
V52 stills grid=5 count=0 route=0
V52 stills grid=5 count=0 route=1
V52 stills grid=24 count=1 route=1
V52 stills grid=26 count=0 route=1
V52 stills grid=15 count=0 route=1partial
"""
        self.assertEqual(list(lab.hud_report(log)), [
            "V52 center edge=4 flags=31 code=10 after_ms=1.00",
            "V52 panel path=2 views=266 tiles=8 bars=3 fills=2 dots=4",
            "V52 stills ready=0 installed=0",
            "V52 stills button=1 hit=1 modules=8",
            "V52 stills grid=21 count=0 route=1",
            "V52 stills grid=3 count=19 route=1",
            "V52 stills grid=15 count=0 route=1",
            "V52 stills grid=3 count=19 route=0",
            "V52 stills grid=5 count=0 route=0"])

    def test_overlapping_time_ranges_and_process_isolation(self):
        log = """
V39 enc backboardd t=1:19200001 n=2 ms=240 max_us=200000 lock_us=20
V16 t=1:19200001 p=1/90 s=1/2 w=1/0 backboardd
V16 t=1:19200001 p=1/8 s=1/3 w=1/1 SpringBoard
V39 slow backboardd pass=1:13440000 lock_us=3
V39 slow backboardd pass=11520000:15360000 lock_us=4
V39 slow backboardd pass=17280000:21000000 lock_us=2
Sumire submit id=3 swap=1 tick=19200000 dt_us=500000
"""
        result = list(lab.render_report(log))
        self.assertIn("backboardd timing windows=1 pipeline=1/90ms submit=1/2ms wait=1/0ms", result)
        self.assertIn("long submit id=3 duration_ms=500.0 logged_slow_enc_spans=3 overlap_ms=400.0", result)

    def test_phases_require_adjacent_active_windows(self):
        def interval(i, inputs=3, off=0, bad=False):
            t = i * 19200000
            return f"""
Sumire tiles tick={t} pairs={10*i} equal={2*i} triples={9*i} back={i} quiet={i} alt=0 biggest=1 cost_us={10*i}
Sumire pace tick={t} limit_us=15625 min_us=15625 under60={i} short=0
Sumire frames tick={t} id={i} merged=0 thin=0 held=0 replaced=0 filter=0
Sumire UI interval: ms=1000 input={inputs} submitted=10 present=10 kicks=10 off={off} volume_ms=0 max_gap_us=91200
""" if not bad else "Sumire tiles tick=broken\n"
        m = "Sumire UI mark=T tick=48000000 filter=0 samples=1 prio=1 copywait=0 pace=1 read=0\n"
        data = (interval(1) + interval(2) + m + interval(3) + interval(4) + interval(5, inputs=0)
                + interval(6, off=1) + interval(9) + interval(10, bad=True) + interval(11))
        report = list(lab.phases(data))
        self.assertEqual(len(report), 2)
        self.assertIn("phase -@0 ASDVW ids=2..2 n=1", report[0])
        self.assertIn("phase T@48000000 ASDTW ids=4..4 n=1", report[1])
        self.assertIn("equal=2/10 return=1/9 quiet=1 alt=0 under60=1 short=0 cost_us=10", report[1])
        self.assertEqual(list(lab.phases(interval(2)+interval(1))), [])

        phases = list(lab.phases(data.replace("mark=T", "mark=5")))
        self.assertIn("phase 5@48000000 ASDTW ids=4..4 n=1", phases[1])
        self.assertIn("phase 7@48000000",list(lab.phases(data.replace("mark=T","mark=7")))[1])

    def test_te_epoch_pairs(self):
        def sample(t, mode, epoch, n):
            return (f"Sumire sync tick={t} mode={mode} epoch={epoch} period=312000 starts={n} plan={n} "
                    f"hit={n} late=0 stale=0 bypass=0 cancel=0\n"
                    f"Sumire phase45 tick={t} epoch={epoch} q0={n} q1=0 q2=0 q3=0 unknown=0 "
                    f"us={n*4000} peak=5100 late_us=0 slow=0 wide=0 phyerr=88888\n")
        data = sample(10,1,0,0)+sample(20,1,0,6)+sample(20,3,1,6)+sample(30,3,1,9)
        result = list(lab.sync_report(data))
        self.assertEqual(len(result),2)
        self.assertIn("sync 1/0 starts=6 planned=6 hit=6",result[0])
        self.assertIn("sync 3/1 starts=3 planned=3 hit=3",result[1])
        self.assertIn("mean_after_copy_ms=4.00 over25=0 wide=0 phy_flags=0x0",result[1])
        self.assertEqual(list(lab.sync_report(sample(20,1,1,6)+sample(25,1,1,4))),[])
        self.assertEqual(list(lab.sync_report(sample(20,1,1,0)+sample(25,1,1,4)[:-9])),[])
        self.assertEqual(list(lab.sync_report(sample(20,1,1,0)+sample(25,1,1,4).replace("q0=4","q0=5"))),[])

    def test_sweep_accounting(self):
        data = """
Sumire poll tick=4 retained=2 slides=1 lost=0 window_us=1300
Sumire squares tick=100 mode=2
Sumire sweep tick=76800100 mode=2 reason=0 visible=100 real=7 repeats=80 hit=76 late=4 missed=3 stale=6 us=16000 peak=520
Sumire sweep tick=76811200 mode=3 reason=2 visible=0 real=0 repeats=0 hit=0 late=0 missed=0 stale=0 us=0 peak=0
"""
        out = list(lab.sweep_report(data))
        self.assertIn("retained=2 slides=1 lost=0 window_ms=1.30",out[0])
        self.assertIn("2 complete label=paired ms=4000.0 real=7 repeats=80 hit=76 late=4",out[1])
        self.assertIn("mean_us=200.0 peak_us=520",out[1])
        self.assertIn("3 inactive label=unknown ms=-",out[2])
        for bad in ("hit=71","hit=81","hit=?"):
            self.assertEqual(list(lab.sweep_report(data.replace("hit=76",bad))),out[::2])
        self.assertEqual(list(lab.sweep_report(data.replace("76800100","76800099"))),out[::2])
        self.assertIn("label=unknown", list(lab.sweep_report(data.replace("tick=100 ","tick=101 ")))[1])
        self.assertEqual(list(lab.sweep_report("Sumire sweeprefuse tick=80 awake=0\n")),["sweep refused tick=80 awake=0"])

    def test_probe_clock_and_hal46(self):
        clock = "Sumire clocks tick=300 vsync=1 src=0 cfg=0 mdp=503 pclk=1 byte=1 pcfg=100 m=1 n=ff d=fe bcfg=100"
        data = """
Sumire keyprobe ready=1
Sumire event id=6 key=e9 down=1 tick=256 off=0
Sumire keyprobe tick=307500 base=300 step=0
Sumire keyprobe tick=3456300 base=300 step=2
Sumire keyprobe tick=11520300 base=300 step=3
Sumire HAL tick=288 event=15 value=1
Sumire HAL tick=299 event=17 value=1
Sumire HAL tick=300 event=18 value=1
Sumire HAL tick=312 event=7 value=1001
Sumire sync tick=400
""" + clock
        self.assertIn(" pclk=1 ", list(lab.sync_report(data))[0])
        self.assertIn(" raw_2334=1 ", list(lab.sync_report(data.replace("keyprobe","unknown")))[0])
        self.assertEqual(list(lab.probe_report(data)),["keyprobe id=6 key=e9 request_ms=16.00,-,180.00,-"])
        self.assertFalse(list(lab.probe_report(data.replace("step=2","step=0"))))
        self.assertFalse(list(lab.probe_report(data.replace("off=0","off=1"))))
        logged, detail, buttons = list(lab.volume_report(data))
        self.assertIn("notify_error=0",logged)
        self.assertIn("scope=1 device_get=0 device_set=1",detail)
        self.assertIn("near_set=0",buttons)

    def test_hal_near_buttons(self):
        data = """
Sumire audio: OP2NullAudio extent read
Sumire HAL tick=30 event=1 value=1
Sumire HAL tick=31 event=2 value=1
Sumire HAL tick=32 event=3 value=1
Sumire HAL tick=33 event=5 value=400
Sumire event id=8 key=e9 down=1 tick=15000 off=0
Sumire kick id=8 swap=88 tick=34200 dt_us=1000
Sumire event id=9 key=ea down=1 tick=53400 off=0
Sumire HAL tick=72600 event=5 value=300
Sumire HAL tick=72601 event=5 value=1001
Sumire HAL tick=19253400 event=6 value=300
"""
        self.assertEqual(list(lab.volume_report(data)),[
            "HAL extent read",
            "HAL logged factory=1 init=1 listed=1 read=0 changed=2 same=1 notify_error=0",
            "HAL near id=9 key=ea dt_ms=1.00 set=300 changed=True",
            "volume up=1 down=1 kicks=1 kick_ms=1.000..1.000 near_set=1"])
        self.assertEqual(list(lab.volume_report("Sumire audio: OP2NullAudio extent read\n")),["HAL extent read"])

    def test_v47_route_values_stay_numeric_and_bind_notice(self):
        data = """
Sumire event id=4 key=e9 down=1 tick=1000 off=0
V47 session tick=2000 level=400 port=1 hz=48000 channels=2 us=7
V47 notice tick=3000 category=2 level=500
V47 session tick=4000 level=500 port=3 hz=48000 channels=2 us=9
"""
        out = list(lab.route_report(data))
        self.assertIn("V47 session n=2 last_level=500 last_port=3 last_hz=48000 last_channels=2 slow_us=9", out)
        self.assertIn("V47 notice n=1 nearby_volume_keys=1 categories=2", out)

    def test_v47_route_observer_lifetime_and_notification_boundaries(self):
        raw = """
OP2 GPU user: V47 session tick=100 level=500 port=0 hz=44100 channels=2 us=7
Sumire event id=5 key=ea down=1 tick=200 off=0
Sumire event id=6 key=e9 down=1 tick=400 off=0
OP2 GPU user: V47 notice tick=3840400 category=1 level=600
V47 notice tick=3840900 category=4 level=600
V47 session tick=4800000 level=555 port=1 hz=44100 channels=1 us=7 broken
V47 session tick=5000000 level=500 port=0 hz=44100 channels=2 us=388692
Sumire event id=8 key=ea down=1 tick=60000000 off=0
OP2 GPU user: V47 session exception
"""
        result = list(lab.route_report(raw.replace("\n","\n\r")))
        self.assertIn("V47 near id=6 key=e9 notices=1 first_ms=200.00 category=1 level=600", result)
        self.assertIn("V47 notice n=1 nearby_volume_keys=1 categories=1",result)
        self.assertIn("V47 sampled_span_ms=260.4 keys_inside=2/3 no_port=2 slow_stop=1", result)
        self.assertIn("V47 session exception", result)

    def test_v47_wake_pairing(self):
        log = """
OP2 FB: display on tick=19200 changed=1
Sumire wakeprime tick=4819200 wake=19200
Sumire wakephase tick=24979200 wake=19200 prime=4819200 mode=1 plan=1 phase=0
Sumire wake first kick tick=24979200 age_ms=1300
"""
        self.assertEqual(list(lab.wake_report(log)),[
            "wake tick=19200 prime_ms=250.00 first_kick_ms=1300.00 mode=1 plan=1 quarter=0"])
        for bad in (log.replace("prime=4819200", "prime=2"),log.replace("age_ms=1300","age_ms=130"),
                    log + "OP2 FB: display off tick=4857600 changed=1\n",log.replace("mode=1","mode=0")):
            self.assertEqual(list(lab.wake_report(bad)),[])
        early = log.replace("prime=4819200 mode=1 plan=1 phase=0","prime=0 mode=1 plan=0 phase=4")
        self.assertIn("quarter=unknown",next(lab.wake_report(early)))

    def test_panel_pairs_missing_interface_and_shutdown(self):
        data = """
Sumire panel tick=20 mode=H auto=1 active=0 frames=0 replay=4 alt=0 skip=0 clones=0 clone_us=0 slow=0 peak=0 cost=0 checks=0 wrong=0
Sumire misr tick=20 mode=H lm=4 pairs=3 diff=1 missed=0 block=0 link=0 pairs2=0 diff2=0 missed2=4 block2=0
Sumire panelend tick=20 old=H reason=0 restore=0
Sumire panel tick=24 mode=J auto=1 active=0 frames=0 replay=0 alt=0 skip=0 clones=1 clone_us=80545 slow=0 peak=0 cost=0 checks=0 wrong=0
Sumire misr tick=24 mode=J lm=0 pairs=0 diff=0 mi
Sumire panelend tick=24 old=J reason=5 restore=0
Sumire panel tick=28 mode=Z auto=0 active=1 frames=98 replay=0 alt=0 skip=0 clones=0 clone_us=0 slow=0 peak=18000 cost=1600000 checks=100 wrong=0
Sumire mdp tick=31 mode=Z epoch=5 shown=1 irq=4000100 polls=99 busy=8 line=0 out_lt_pp=0 peak=0 fifo=0 timeout=0
"""
        out="\n".join(lab.panel_report(data))
        self.assertIn("intf1_underrun=1",out)
        self.assertIn("mixer=4 diff=1/3 missed=0",out)
        self.assertIn("interface=0 diff=- missed=4",out)
        self.assertIn("display J@24 auto end=5",out)
        self.assertIn("misr=unobserved",out)
        self.assertIn("display Z@28 manual end=open",out)
        self.assertIn("mean_copy_ms=16.00",out)

    def test_panel_timeout_splits_phase_without_mark(self):
        def window(i, mode, epoch, shown):
            t=i*19200000
            return f"""
Sumire mdp tick={t} mode={mode} epoch={epoch} shown={shown} irq=100 polls=99 busy=8 line=0 out_lt_pp=0 peak=0 fifo=0 timeout=0
Sumire tiles tick={t} pairs={i} equal=0 triples={i} back=0 quiet=0 alt=0 biggest=1 cost_us={i}
Sumire pace tick={t} limit_us=15625 min_us=15625 under60=0 short=0
Sumire frames tick={t} id={i} merged=0 thin=0 held=0 replaced=0 filter=0
Sumire UI interval: ms=1000 input=1 submitted=10 present=10 kicks=10 off=0 volume_ms=0 max_gap_us=10000
"""
        log = (window(1,"Z",5,0)+window(2,"Z",5,1)+window(3,"Z",5,1)+window(4,"E",6,1)
               +window(5,"E",6,0)+window(6,"E",6,0))
        out=list(lab.phases(log))
        self.assertEqual(len(out),2)
        self.assertIn("display=Z/5 ids=3..3 n=1",out[0])
        self.assertIn("display=E/6 ids=6..6 n=1",out[1])

    def test_profile_format_without_daemon_claim(self):
        row="Sumire jobs format=1 valid=1 keys=20 matched=18 target=1 bytes=1113"
        self.assertEqual(list(lab.trial_report(row)),[row])

    def test_temperature_sources(self):
        log = """
OP2 TOP: 767MHz T70C! busy 50%/400 emmc 100KB/s
OP2 TOP: 1536MHz T58C busy 100%/400 emmc 0KB/s
OP2Battery: soc 0x1f (13%) 3507mV -27ma temp=70.00C external=1 charging=0 full=0 sram_v=0 sram_t=0
"""
        self.assertEqual(list(lab.trial_report(log)), [
            "CPU TOP n=2 throttled=1 MHz=767..1536 SoC_C=58..70 busy_p50=50%/400",
            "battery last_soc=13% charging=0 last_valid_C=- valid_n=0 latest_valid=0"])

    def test_ram_and_audio_stages(self):
        data = """
Sumire volatile: mode=3 var_ram_mib=96 persistent=0
Sumire audio: validated 293 root blocks in RAM
Sumire audio: volatile profile stage=3 error=22 residual=0 verified=0
Sumire services id=22 mediaserverd=0 mediaremoted=1 audiomxd=0 searchd=1 kbd=1
Sumire services id=23 mediaserverd=1 mediaremoted=1 audiomxd=0 searchd=1 kbd=1
Sumire volatile: full, refusing write
OP2Battery: soc 0x1f (13%) 3507mV -27ma temp=49.70C external=1 charging=0 full=0 sram_v=1 sram_t=1
OP2Battery: soc 0x17 (10%) 3660mV 0ma temp=73.00C external=1 charging=0 full=0 sram_v=0 sram_t=0
"""
        result = list(lab.trial_report(data))
        self.assertIn("Sumire audio: volatile profile stage=3 error=22 residual=0 verified=0", result)
        self.assertIn("volatile ENOSPC x1", result)
        self.assertIn("service samples n=2 mediaserverd=1 mediaremoted=2 audiomxd=0 searchd=2 kbd=2 "
                      "media_first_id=23 media_last_id=23", result)
        self.assertIn("battery last_soc=10% charging=0 last_valid_C=49.70 valid_n=1 latest_valid=0", result)

    def test_link_modes_and_sticky_flags(self):
        def window(i,m):
            t=19200000*i
            return f"""
Sumire usage tick={t} pub=1 inc={i*7} dec={i*6} traps=0 live={i} peak=9 close=0 missing=0 invalid=0 busy_write={i}
Sumire tx tick={t} mode={m} kicks={i*11} busy={i} armed=1 capped=0 defers={i*3} stat=15 fifo=80 irq=1000100 timeout=0 pll=0
Sumire traffic tick={t} near={i*29} busy={i*3} waits={i*2} capped=0 moved=0 us={i*5500} peak=4000 stat=14
Sumire verify tick={t} enabled=1 copied={i*10} diff={i} px=5 later={i*9} altered=0 drift=0 rough=2 peak=6 cost_us={i*700} max_us=100 slow=0
Sumire tiles tick={t} pairs={10*i} equal={2*i} triples={9*i} back={i} quiet={i} alt=0 biggest=1 cost_us={10*i}
Sumire pace tick={t} limit_us=15625 min_us=15625 under60={i} short=0
Sumire frames tick={t} id={i} merged=0 thin=0 held=0 replaced=0 filter=0
Sumire UI interval: ms=1000 input=3 submitted=10 present=10 kicks=10 off=0 volume_ms=0 max_gap_us=91200
"""
        markers=("Sumire UI mark=M tick=100 filter=0 samples=1 prio=1 copywait=0 pace=0 read=0 tx=1 use=1 check=1\n",
                 "Sumire UI mark=P tick=48000000 filter=0 samples=1 prio=1 copywait=0 pace=0 read=0 tx=2 use=1 check=1\n")
        log=markers[0]+window(1,1)+window(2,1)+markers[1]+window(3,2)+window(4,2)
        output=list(lab.phases(log.replace("\n","\n\r")))
        self.assertEqual(len(output),4)
        self.assertIn("ASDVWGIX ids=2..2",output[0])
        self.assertIn("GIX n=1 busy_before=1/11 defers=3 gpu_busy=3/29 waits=2 caps=0 wait_ms=5.5",output[1])
        self.assertIn("PIX n=1",output[3])
        self.assertIn("copy_diff=1/10 late_diff=0/9",output[3])
        self.assertIn("use=7/6 busy_write=1",output[3])
        result=list(lab.link_report(log))
        self.assertIn("DSI flags observed cmd_fifo_0x80=1 lane_0xcccc0000=0 irq_error=1 pll_unlock=0",result)
        for corrupt in [window(2,1).replace("max_us=100","max_us=broken"),
                        window(2,1).replace("near=58","near=0"), window(2,0),
                        window(2,1).replace("enabled=1","enabled=0")]:
            self.assertFalse(any(line.startswith("panel ") for line in lab.phases(markers[0]+window(1,1)+corrupt)))
        self.assertFalse(list(lab.link_report("Sumire tx tick=1 mode=1 kicks=7")))

    def test_profile_attributes_and_texture_types(self):
        line="Sumire profile step=3 mask=2a0 oldid=0 mode=644 links=1 bytes=611"
        self.assertIn(line,list(lab.trial_report(line)))
        warnings=("draw: vertex constant buffer 1 is not bound: it reads zeros\n"
                  "draw: fragment texture 0 is not bound: it reads zeros")
        result=list(lab.gpu_report(warnings))
        self.assertIn("missing constant buffer bindings logged=1",result)
        self.assertIn("missing texture bindings logged=1",result)
        self.assertFalse(any("73.00" in line or "verified=1" in line for line in result))

    def test_texture_failure_despite_successful_draw(self):
        data = """
OP2 GPU Client: gemNew 1835008 bytes refused: no contiguous memory below 4 GB
OP2 GPU user: M backboardd: L draw: fragment texture 0 is not bound: it reads zeros
OP2 GPU user: M backboardd: L draw: vertex constant buffer 2 is not bound: it reads zeros
M backboardd: S 300 commits, 451 draws (0 failed, 0 skipped)
Sumire alloc size=1835008 reserved=1900544 ok=1 us=20 tick=1
Sumire alloc size=1835008 reserved=0 ok=0 us=60000 tick=2
Sumire pool tick=42 medium=1 fallback=1 rescued=0 refused=1 slow=1
"""
        result = list(lab.gpu_report(data))
        self.assertIn("gemNew contiguous refused 1835008B=1", result)
        self.assertIn("missing texture bindings logged=1", result)
        self.assertIn("alloc logged size=1835008 n=2 pool_ok=1 refused=1 max_us=60000", result)
        self.assertIn("M backboardd: S 300 commits, 451 draws (0 failed, 0 skipped)", result)
        self.assertIn("Sumire pool tick=42 medium=1 fallback=1 rescued=0 refused=1 slow=1", result)

    def test_late_swap_after_sampling_stops(self):
        data = """
Sumire UI mark=A tick=10 filter=0 samples=1
Sumire UI mark=Q tick=20 filter=0 samples=0
Sumire event id=16 key=0 down=1 tick=20000 off=0
Sumire event id=16 key=0 down=0 tick=58400 off=0
Sumire UI mark=S tick=59000 filter=0 samples=1
Sumire submit id=16 swap=1101 tick=123490074 dt_us=6430733
Sumire kick id=16 swap=1101 tick=123635744 dt_us=6438320
Sumire UI stacks begin 333 tick=123635745
Sumire UI stacks end 333 tick=123672745
"""
        self.assertIn("16 touch on 0/0 2 6430.7 6438.3 - - -", lab.report(data))
        self.assertFalse(any("touch on" in x for x in lab.report(data, first_id=17)))

    def test_do_not_borrow_response(self):
        data = """
Sumire event id=1 key=40 down=1 tick=19200 off=0
Sumire event id=2 key=0 down=1 tick=38400 off=0
Sumire submit id=1 swap=11 tick=57600 dt_us=2000
Sumire kick id=2 swap=12 tick=76800 dt_us=2000
"""
        self.assertIn("1 home on 1/1 ? - - - - -", lab.report(data))
        self.assertIn("2 touch on 1/1 ? - 2.0 - - -", lab.report(data))

    def test_power_cycle_repeated_light(self):
        data = """
Sumire event id=1 key=30 down=1 tick=19200 off=0
OP2 FB: display off tick=38400 changed=1
Sumire blank tick=57600
Sumire WLED: off readback=00 tick=76800
Sumire event id=2 key=30 down=1 tick=96000 off=1
OP2 FB: display on tick=115200 changed=1
Sumire WLED: on readback=80 tick=134400
Sumire wake first kick tick=153600 age_ms=2
Sumire WLED: off readback=00 tick=172800
Sumire WLED: on readback=80 tick=192000
Sumire event id=3 key=30 down=1 tick=211200 off=0
Sumire WLED: off readback=80 tick=230400
"""
        self.assertEqual(list(lab.power_report(data)), [
            "power id=1 expected=off display_ms=1.0 blank_ms=2.0 wled_ms=off@3.0",
            "power id=2 expected=on display_ms=1.0 first_kick_ms=3.0 wled_ms=on@2.0,off@4.0,on@5.0",
            "power id=3 expected=off display=unobserved"])

    def test_io(self):
        self.assertIsNone(lab.percentile([], 95))
        self.assertEqual(lab.percentile(range(1, 101), 95), 95)
        data = """
Sumire IO2 tick=1 prio=1 root_n=2 root_us=2000 wait_us=6000 peak_us=5000 write_us=500 wqmax_us=1 yield=3 lent_us=51
Sumire IO2 tick=2 prio=0 root_n=0 root_us=0 wait_us=0 peak_us=0 write_us=400 wqmax_us=1 yield=0 lent_us=0
Sumire pixels tick=2 checked=1 changed=0 large=0 aba=0 copywait=0 waited=0 late=0 copy_us=6331
V40 mrt backboardd tmp=10 ok=500 no43=0 other=0 begin=0 lock=0
"""
        summary = lab.report(data, compact=True)
        self.assertIn("root prio=1 nwin=1 n=2 mean_wait_ms=3.00 window_peak_ms p50=5.0 p95=5.0 max=5.0 yield_calls=3", summary)
        self.assertIn("V40 mrt backboardd tmp=10 ok=500 no43=0 other=0 begin=0 lock=0", summary)

    def test_truncated(self):
        data = """
Sumire UI stacks begin 3 tick=10
lost
Sumire UI stacks begin 4 tick=20
saved
Sumire UI stacks end 4 tick=30
Sumire UI stacks begin 5 tick=40
cut
"""
        self.assertEqual(list(stacks.blocks(data, 3, 5)), ["Sumire UI stacks begin 4 ", "saved"])
        self.assertEqual(list(stacks.blocks(data, 3, 3)), [])


if __name__ == "__main__":
    unittest.main()
