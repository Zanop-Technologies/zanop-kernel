import math, time
from time import sleep
start = time.time()
print(start)
print(time.time() == start)
print(time.sleep(1))
elapsed = time.time() - start
print(elapsed >= 1, elapsed < 1.05)
before = time.time()
sleep(0.25)
elapsed = time.time() - before
print(elapsed >= 0.25, elapsed < 0.3)
before = time.time()
sleep(0)
print(time.time() == before)
sleep(0.0001)
print(time.time() > before)
print(math.floor(time.time() - start))
for bad in [-1, math.nan, math.inf, '1', None]:
    try:
        sleep(bad)
    except ValueError as e:
        print("ValueError:", e)
    except OverflowError as e:
        print("OverflowError:", e)
    except TypeError as e:
        print("TypeError:", e)
try:
    sleep()
except TypeError as e:
    print(e)
try:
    time.time(1)
except TypeError as e:
    print(e)
