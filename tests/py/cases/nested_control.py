total = 0
for i in range(1, 4):
    for j in range(1, 4):
        if j == 2:
            continue
        if i == 3:
            break
        total = total + i * j
print(total)
def first_even(items):
    for x in items:
        if x % 2 == 0:
            return x
    return None
print(first_even([1, 3, 4, 6]))
print(first_even([1, 3]))
n = 0
while n < 3:
    if n == 1:
        n = n + 1
        continue
    print(n)
    n = n + 1
else_hit = 0
if else_hit:
    print("no")
else:
    print("else branch")
