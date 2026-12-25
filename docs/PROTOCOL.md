# Wire protocol, version 1

Binary over TCP. Little-endian, fixed-size messages, fields naturally aligned.
[messages.h](../src/protocol/messages.h) checks every size and offset below at compile time.

## Header: 8 bytes, on every message

| Offset | Field | Type | Notes |
| --- | --- | --- | --- |
| 0 | length | u16 | whole message, header included |
| 2 | type | u8 | |
| 3 | version | u8 | 1 |
| 4 | sequence | u32 | inbound: chosen by the client, not checked. Outbound: counts the messages on this connection from 1, so a client can detect a gap |

## Client to server

| Type | Message | Size |
| --- | --- | --- |
| 1 | NewOrder | 32 |
| 2 | CancelOrder | 16 |
| 3 | ModifyOrder | 32 |
| 4 | Login | 16 |

**NewOrder**: clientOrderId u32 @8, symbolId u32 @12, price i64 @16 (ignored for Market), quantity u32 @24, side u8 @28, order type u8 @29, time in force u8 @30, flags u8 @31 (bit 0 = post-only).

**CancelOrder**: clientOrderId u32 @8, symbolId u32 @12.

**ModifyOrder**: clientOrderId u32 @8, symbolId u32 @12, new price i64 @16, new total quantity u32 @24, padding u32 @28 (must be 0).

**Login**: clientId u32 @8, flags u32 @12 (bit 0 = also send market data; other bits must be 0).

| Field | Values |
| --- | --- |
| side | 0 buy, 1 sell |
| order type | 0 limit, 1 market |
| time in force | 0 GTC, 1 IOC, 2 FOK |

## Server to client

| Type | Message | Size | Layout |
| --- | --- | --- | --- |
| 101 | LoginAccepted | 16 | clientId u32 @8, padding u32 @12 |
| 102 | Accepted | 56 | OrderUpdate |
| 103 | Rejected | 56 | OrderUpdate, detail = reject reason |
| 104 | Trade | 56 | OrderUpdate, detail = role |
| 105 | Cancelled | 56 | OrderUpdate, detail = cancel reason |
| 106 | Modified | 56 | OrderUpdate |
| 107 | TopOfBook | 64 | below |
| 108 | LevelUpdate | 56 | below |

Messages 102 to 108 have `commandSequence` u64 @8 (the command that caused it) and `eventSequence` u64 @16 (increases by one per engine event; you see only the events that concern you, so expect gaps).

**OrderUpdate**: price i64 @24, clientOrderId u32 @32, symbolId u32 @36, quantity u32 @40, remaining u32 @44, side u8 @48, detail u8 @49, padding 6 bytes @50.

| Message | quantity | remaining |
| --- | --- | --- |
| Accepted | order total | order total |
| Modified | new total | new total minus filled |
| Cancelled | quantity cancelled | 0 |
| Trade | quantity of this trade | left on the recipient's own order |
| Rejected | as sent | 0 |

**LevelUpdate**: price i64 @24, quantity u64 @32 (0 = level is gone), symbolId u32 @40, orderCount u32 @44, side u8 @48, padding 7 bytes @49.

**TopOfBook**: bidPrice i64 @24, bidQuantity u64 @32, askPrice i64 @40, askQuantity u64 @48, symbolId u32 @56, padding u32 @60. Quantity 0 means that side is empty.

| Trade role | Meaning |
| --- | --- |
| 0 | your resting order traded |
| 1 | your incoming order traded |
| 2 | public print (market data): clientOrderId and remaining are 0, side is the incoming order's |

| Reject reason | | | |
| --- | --- | --- | --- |
| 1 | invalid command | 9 | post-only not allowed on this order |
| 2 | unknown symbol | 10 | price out of range |
| 3 | invalid side | 11 | duplicate order id |
| 4 | invalid order type | 12 | book full |
| 5 | invalid time in force | 13 | post-only would trade |
| 6 | invalid flags | 14 | unknown order |
| 7 | invalid quantity | 15 | client already connected (reply to Login) |
| 8 | market order with GTC | | |

| Cancel reason | |
| --- | --- |
| 1 | requested |
| 2 | IOC remainder |
| 3 | FOK not fillable |
| 4 | modified to or below the filled quantity |

## Event order

One new order gives `Accepted`, then `Trade`s in match order, then `Cancelled` if a remainder is dropped. A modify that trades gives `Modified`, then `Trade`s. A rejected command gives `Rejected` and nothing else.

Market data is interleaved: a `LevelUpdate` follows the last trade at its level, and at most one `TopOfBook` ends the command, only if the touch changed. During a modify a level may be reported twice.

A new market data subscriber first receives the current book as `LevelUpdate`s and one `TopOfBook` per symbol, then live updates.

## Disconnects

The server closes the connection on a bad length, type or version, non-zero padding, a command before login, a second login on the same connection, no login within 5 seconds, or when the client falls more than 4 MiB behind on reading. Invalid field values are not a reason: they get a `Rejected`.

Half-closing the connection counts as disconnecting. Resting orders stay in the book.
