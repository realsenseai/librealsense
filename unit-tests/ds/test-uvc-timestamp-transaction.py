# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
"""Exercise the actual capture timestamp transaction under concurrent pin callbacks."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'src/uvc-sensor.cpp').read_text()
start = source.index('                    std::unique_lock< std::mutex > timestamp_lock( _timestamp_lock );')
end = source.index('                    timestamp_lock.unlock();', start) + len('                    timestamp_lock.unlock();')
transaction = source[start:end]
fixture = r'''#include <atomic>
#include <cassert>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
struct frame { bool metadata; int counter; bool hardware; };
struct stream_state {int last_timestamp=0, last_frame_number=0, base=0;};
struct reader {
 std::atomic<bool> metadata{false};
 bool get_frame_timestamp_domain(const std::shared_ptr<frame>&) {return metadata;}
};
std::atomic<unsigned> errors{0};
struct sensor {
 std::mutex _timestamp_lock;
 std::unique_ptr<reader> _timestamp_reader{new reader};
 std::shared_ptr<frame> generate_frame_from_data(bool input, int, reader* r, int, int, int) {
  r->metadata=input;
  std::this_thread::yield();
  auto f=std::make_shared<frame>();f->metadata=input;
  f->counter=r->metadata?101:7;
  std::this_thread::yield();
  return f;
 }
 void capture(bool f) {
  stream_state data;auto stream=&data;int system_time=0;
  TRANSACTION
  if(fr->counter!=(f?101:7) || timestamp_domain!=f) ++errors;
 }
};
int main() {
 sensor s;
 for (int round=0;round<4;++round) {
  std::thread a([&] {for(int i=0;i<10000;++i) s.capture(true);});
  std::thread b([&] {for(int i=0;i<10000;++i) s.capture(false);});
  a.join();b.join();
 }
 assert(s._timestamp_lock.try_lock());s._timestamp_lock.unlock();
 std::cout<<"80000 frame timestamp transactions; inconsistent="<<errors<<"\n";
 return errors?1:0;
}
'''.replace('TRANSACTION', transaction)
with tempfile.TemporaryDirectory(prefix='uvc-timestamp-') as directory:
    p=Path(directory);(p/'test.cpp').write_text(fixture)
    subprocess.run(['c++','-std=c++14','-O2','-pthread',str(p/'test.cpp'),'-o',str(p/'test')],check=True)
    subprocess.run([str(p/'test')],check=True,timeout=20)
    # The unchanged operation ordering without the new lock must reproduce the race.
    before=fixture.replace('std::unique_lock< std::mutex > timestamp_lock( _timestamp_lock );','').replace('                    timestamp_lock.unlock();','')
    (p/'before.cpp').write_text(before)
    subprocess.run(['c++','-std=c++14','-O2','-pthread',str(p/'before.cpp'),'-o',str(p/'before')],check=True)
    assert subprocess.run([str(p/'before')],timeout=20).returncode==1, 'Race did not reproduce; retain diagnostic failure'
