# Likely interview questions

No answers here on purpose. When development is finished, run one quiz from this file and correct the answers.

## Order book
1. Walk through what happens in memory when a limit order arrives, does not cross, and rests.
2. What is the complexity of add, cancel, match and best price? Where does each one touch memory?
3. Why 32-bit pool indexes instead of pointers?
4. What makes a list "intrusive", and why does that give O(1) cancel?
5. How does the hierarchical bitmap find the next occupied level across a gap of 50,000 empty ones? How many words does it read?
6. Why does `next()` need a special case for bit 63?
7. Why is a flat array the right choice for price levels here? When would it be the wrong one?
8. What does the pool do when it is full, and why is the check made before matching?

## Hash map
9. How does backward-shift deletion work, and what goes wrong with tombstones over a long run?
10. Why can the table never be full? What would `find` do if it were?
11. Why is the hash seeded, and why does that not break deterministic replay?

## Matching rules
12. Why does modify carry the total quantity and not the remaining quantity?
13. Exactly when does a modify keep priority? Why is that fair to others in the queue?
14. How is FOK checked without changing the book, and what is its worst case?
15. Why must the post-only check come before `Accepted`?

## C++
16. Why is the event sink a template parameter and not a virtual interface?
17. Why `memcpy` and not `reinterpret_cast` when decoding? What does the compiler make of it?
18. What does `std::has_unique_object_representations` prove, and why does this project rely on it?
19. Is it legal to cast the byte 200 to `enum class Side : uint8_t`? Why?
20. What does `noexcept` on `onCommand` promise, and what happens if it is broken?

## Concurrency
21. Which writes does the release store in `tryPush` make visible, and to whom?
22. What could go wrong if both operations were relaxed? Would you see it on x86?
23. Why does each side of the ring cache the other side's index?
24. What is false sharing, and which lines in the ring prevent it?
25. Why is matching single-threaded? How would you scale to more symbols?
26. Why does the publisher drain the control ring after it reads the event ring and not before?
27. Why may only the gateway close a socket? Describe the bug if the publisher did it.
28. What happens, step by step, when the publisher falls behind? And when the disk does?

## Durability
29. What can async mode lose that sync mode cannot? Who has seen what at that moment?
30. What is group commit, and why does it help more at high load?
31. Why does the engine stop after one failed fsync instead of retrying?
32. How does startup tell a torn tail from corruption in the middle? When does it refuse although a human might say it is fine?
33. Why does killing the process not test power loss?

## Testing and measurement
34. Why compare with a slow reference book? What kind of bug would both share?
35. How does the shrinker turn 3,000 commands into 2?
36. How do you know the differential test would notice a bug?
37. What is coordinated omission, and how does the load generator avoid it?
38. Why report p99.9 and max and not the average?
39. What does the timer itself cost, and how does that affect the p50?
40. Tell the story of an optimisation that did not work.
41. Prefetching did not reduce cache misses, yet halved the cycles. How?
42. Why does prefetching not help latency when the engine is keeping up?
43. Why was the first "10x faster" result wrong, and how was that noticed?
44. What do huge pages change, and which counter shows it?
