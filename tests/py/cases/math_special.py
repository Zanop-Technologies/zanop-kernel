import math
inf = math.inf
nan = math.nan
print(inf, -inf, nan, [inf, nan])
print(math.isinf(inf), math.isinf(-inf), math.isinf(1), math.isnan(nan), math.isnan(inf))
print(math.isfinite(1.5), math.isfinite(nan), math.isfinite(-inf))
print(nan == nan, nan != nan, nan < 1, nan >= 1, inf > 1, inf == inf, -inf < 0)
print(math.sqrt(inf), math.exp(-inf), math.exp(-1000), math.log(inf), math.atan(inf))
print(math.pow(inf, 0), math.pow(1, nan), math.pow(2, -inf), math.pow(inf, -1))
print(math.pow(10, 30), math.pow(-10, 31), math.pow(2, 100), math.exp(50), math.pow(10, 300))
print(math.pow(2, 0 - 1074) > 0, math.pow(2, 1023) / math.pow(2, 1022))
print(f"{inf:.2f} {-inf:8.1f} {nan:>6.2f}")
print(math.hypot(math.pow(10, 200), 0) == math.pow(10, 200))
print(math.floor(math.pow(2, 62)), int(-math.pow(2, 63)))
print(math.pow(10, 30) // 1 == math.pow(10, 30))
