x = 42
name = "zanop"
print(f"x={x} name={name}")
print(f"{x + 1} {x * 2} {len(name)}")
print(f"{{literal}} {x} {{{x}}}")
print(f"{name!r} {x!r} {name!s}")
print(f'{"nested"} {name[1:3]} {[1, 2][0]}')
print(f"{x:5d}|{x:<5d}|{x:^5d}|{x:>5d}|{x:05d}|{x:+d}")
print(f"{x:*^9}|{x:#<6}|{x:x} {x:X} {x:#x} {x:o} {x:b} {x:#b}")
pi = 3.14159265
print(f"{pi:.2f} {pi:8.3f} {pi:<8.1f}| {-pi:+.0f} {2:.2f}")
print(f"{1234567:,d} {1234567.891:,.2f} {-1234:,}")
print(f"{name:>8}|{name:<8}|{name:^8}|{name:.3}|{name:-^11}")
w = 7
p = 1
print(f"{pi:{w}.{p}f}|{name:>{w}}")
print(f"{f'{x}-{x}'} {f'{name:>{w}}'}")
print(f"{x > 10 and x} {x == 42} {True} {None}")
print(f"{0.125:.2f} {0.375:.2f} {2.5:.0f} {3.5:.0f} {0.999:.2f}")
print(f"{ {'a': 1}['a'] }")
print(f"{x!r:>6}|{name!r:>9}")
print(f"")
print(f"plain")
d = {"k": 5}
print(f"{d['k']} {d}")
total = 0
for i in range(3):
    total = total + i
    print(f"i={i} total={total:3d}")
