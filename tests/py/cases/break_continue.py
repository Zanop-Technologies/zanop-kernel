for i in range(10):
    if i == 2:
        continue
    if i == 5:
        break
    print(i)
i = 0
while True:
    i = i + 1
    if i % 2 == 0:
        continue
    if i > 7:
        break
    print(i)
