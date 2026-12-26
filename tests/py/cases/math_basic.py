import math
from math import sin, cos as cosine
print(math.pi, math.e, math.tau)
print(math.sqrt(16), math.sqrt(2), math.sqrt(0), math.sqrt(16) == 4)
print(math.floor(2.7), math.floor(-2.7), math.floor(5), math.floor(-3.0))
print(math.ceil(2.1), math.ceil(-2.1), math.ceil(5), math.ceil(4.0))
print(math.trunc(2.9), math.trunc(-2.9), math.fabs(-3), math.floor(True))
print(math.pow(2, 10), math.pow(2, -1), math.pow(2, 0.5), math.pow(-2, 3), math.pow(-2, 2))
print(math.pow(10, 15) == 1000000000000000, math.pow(9, 0.5), math.pow(0, 0), math.pow(0, 3))
print(math.exp(0), math.exp(1), math.exp(-1), math.exp(10))
print(math.log(1), math.log(10), math.log(math.e), math.log(8, 2), math.log(0.5))
print(math.log2(1024), math.log2(3), math.log10(1000), math.log10(1000) == 3, math.log10(2))
print(sin(0), sin(1), sin(math.pi / 2), sin(math.pi / 6), sin(-2), sin(100000))
print(cosine(0), cosine(1), cosine(math.pi), cosine(3.5), cosine(-5), cosine(100000))
print(math.tan(0), math.tan(1), math.tan(math.pi / 4), math.tan(2), math.tan(-3.5))
print(math.asin(1), math.asin(-0.5), math.acos(1), math.acos(-1), math.acos(0.5))
print(math.atan(1), math.atan(-10), math.atan(0.3), math.atan2(1, 1), math.atan2(1, -1))
print(math.atan2(-1, -1), math.atan2(0, -1), math.atan2(0, 1), math.atan2(5, 0))
print(math.hypot(3, 4), math.hypot(5, 12) == 13, math.fmod(7.5, 2), math.fmod(-7, 3))
print(math.degrees(math.pi), math.radians(180), math.degrees(1))

# identities over a range of arguments
worst = 0.0
for i in range(-50, 51):
    x = i * 0.37
    worst = max(worst, abs(sin(x) * sin(x) + cosine(x) * cosine(x) - 1))
    worst = max(worst, abs(math.tan(x) * cosine(x) - sin(x)))
    worst = max(worst, abs(math.log(math.exp(x)) - x))
    worst = max(worst, abs(math.atan(math.tan(x / 20)) - x / 20))
print(worst < 0.00000000000001)
