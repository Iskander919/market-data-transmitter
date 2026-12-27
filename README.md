# General description 

# Description of market data protocols
## Market data protocol review
Market data prtocol is a form of Simple Binary Protocol (SBE). It transmits 
data from Exchnage side to Client side via UDP. The format of the protocol
is represented by the following table:

<table border="1" cellpadding="8" cellspacing="0" style="border-collapse: collapse; text-align: center; width: 100%; margin-bottom: 15px;">
  <caption><strong>Client requests: TCP, 36 bytes; zero-based offsets; native byte order</strong></caption>
  <tr>
    <th width="80">Bytes</th><th width="45" title="Size in bytes">Size</th><th>Field</th><th>Type</th><th>Values / meaning</th>
  </tr>
  <tr><td>0</td><td>1</td><td>Start of frame</td><td><code>uint8_t</code></td><td><code>0xAA</code></td></tr>
  <tr><td>1</td><td>1</td><td><code>requestType</code></td><td><code>uint8_t</code></td><td>INVALID = 0, NEW = 1, CANCEL = 2</td></tr>
  <tr><td>2&#8209;5</td><td>4</td><td><code>clientId</code></td><td><code>uint32_t</code></td><td>Client identifier</td></tr>
  <tr><td>6&#8209;9</td><td>4</td><td><code>tickerId</code></td><td><code>uint32_t</code></td><td>Instrument identifier</td></tr>
  <tr><td>10&#8209;17</td><td>8</td><td><code>orderId</code></td><td><code>uint64_t</code></td><td>NEW: client order ID; CANCEL: market order ID</td></tr>
  <tr><td>18</td><td>1</td><td><code>sideValue</code></td><td><code>int8_t</code></td><td>INVALID = 0, BUY = 1, SELL = -1</td></tr>
  <tr><td>19&#8209;26</td><td>8</td><td><code>priceValue</code></td><td><code>int64_t</code></td><td>Order price</td></tr>
  <tr><td>27&#8209;34</td><td>8</td><td><code>qty</code></td><td><code>uint64_t</code></td><td>Order quantity</td></tr>
  <tr><td>35</td><td>1</td><td>End of frame</td><td><code>uint8_t</code></td><td><code>0xFF</code></td></tr>
</table>

<table border="1" cellpadding="8" cellspacing="0" style="border-collapse: collapse; text-align: center; width: 100%; margin-bottom: 15px;">
  <caption><strong>Client responses: TCP, 52 bytes; zero-based offsets; native byte order</strong></caption>
  <tr>
    <th width="80">Bytes</th><th width="45" title="Size in bytes">Size</th><th>Field</th><th>Type</th><th>Values / meaning</th>
  </tr>
  <tr><td>0</td><td>1</td><td>Start of frame</td><td><code>uint8_t</code></td><td><code>0xAA</code></td></tr>
  <tr><td>1</td><td>1</td><td><code>responseStatus</code></td><td><code>uint8_t</code></td><td>INVALID = 0, ACCEPTED = 1, CANCELED = 2, FILLED = 3, CANCEL_REJECTED = 4, REJECTED = 5</td></tr>
  <tr><td>2&#8209;5</td><td>4</td><td><code>clientId</code></td><td><code>uint32_t</code></td><td>Client identifier</td></tr>
  <tr><td>6&#8209;9</td><td>4</td><td><code>tickerId</code></td><td><code>uint32_t</code></td><td>Instrument identifier</td></tr>
  <tr><td>10&#8209;17</td><td>8</td><td><code>marketOrderId</code></td><td><code>uint64_t</code></td><td>Exchange-assigned order identifier</td></tr>
  <tr><td>18&#8209;25</td><td>8</td><td><code>clientOrderId</code></td><td><code>uint64_t</code></td><td>Client-assigned order identifier</td></tr>
  <tr><td>26</td><td>1</td><td><code>sideValue</code></td><td><code>int8_t</code></td><td>INVALID = 0, BUY = 1, SELL = -1</td></tr>
  <tr><td>27&#8209;34</td><td>8</td><td><code>priceValue</code></td><td><code>int64_t</code></td><td>Order or execution price, depending on response status</td></tr>
  <tr><td>35&#8209;42</td><td>8</td><td><code>qty</code></td><td><code>uint64_t</code></td><td>Quantity; meaning depends on response status</td></tr>
  <tr><td>43&#8209;50</td><td>8</td><td><code>leavesQty</code></td><td><code>uint64_t</code></td><td>Remaining quantity reported for the order</td></tr>
  <tr><td>51</td><td>1</td><td>End of frame</td><td><code>uint8_t</code></td><td><code>0xFF</code></td></tr>
</table>

<table border="1" cellpadding="8" cellspacing="0" style="border-collapse: collapse; text-align: center; width: 100%;">
  <caption><strong>Incremental market updates: UDP, 40 bytes; zero-based offsets; native byte order</strong></caption>
  <tr>
    <th width="80">Bytes</th><th width="45" title="Size in bytes">Size</th><th>Field</th><th>Type</th><th>Values / meaning</th>
  </tr>
  <tr><td>0</td><td>1</td><td>Start of frame</td><td><code>uint8_t</code></td><td><code>0xAA</code></td></tr>
  <tr><td>1</td><td>1</td><td><code>marketUpdateType</code></td><td><code>uint8_t</code></td><td>INVALID = 0, ADD = 1, MODIFY = 2, CANCEL = 3, TRADE = 4</td></tr>
  <tr><td>2&#8209;9</td><td>8</td><td><code>orderId</code></td><td><code>uint64_t</code></td><td>Market order ID; ORDER_ID_INVALID for TRADE</td></tr>
  <tr><td>10&#8209;13</td><td>4</td><td><code>tickerId</code></td><td><code>uint32_t</code></td><td>Instrument identifier</td></tr>
  <tr><td>14&#8209;21</td><td>8</td><td><code>priceValue</code></td><td><code>int64_t</code></td><td>Order or execution price, depending on update type</td></tr>
  <tr><td>22&#8209;29</td><td>8</td><td><code>quant</code></td><td><code>uint64_t</code></td><td>Quantity; meaning depends on update type</td></tr>
  <tr><td>30&#8209;37</td><td>8</td><td><code>priorityValue</code></td><td><code>uint64_t</code></td><td>Order priority; PRIORITY_INVALID for TRADE and CANCEL caused by a full fill</td></tr>
  <tr><td>38</td><td>1</td><td><code>sideValue</code></td><td><code>int8_t</code></td><td>INVALID = 0, BUY = 1, SELL = -1; aggressor side for TRADE</td></tr>
  <tr><td>39</td><td>1</td><td>End of frame</td><td><code>uint8_t</code></td><td><code>0xFF</code></td></tr>
</table>

# To do:
1 Limit Order Book\
2 Order Gateway Server: TCP connection manager\
2.1 TCP messages serializer and deserializer\
2.2 epoll server\
2.3 Bind it all with matching engine via LF queues\
3 TLS\
4 Connect it all together\
5 Tests\
6 Implement DPDK UDP market updater

# Installation
## Requirments
OS: Linux

## Installation steps
1 Clone the repository: ```git clone git@github.com:Iskander919/market-data-transmitter```\
2 Configure the project: ```cmake -S . -B build```\
3 Build the project: ```cmake --build build```\
4 Launch the project:\
4.1 Locally: ```./market_data_transmitter -l 0,1 --main-lcore=0 \
  --no-pci --no-huge --no-shconf --no-telemetry \
  --vdev=net_pcap0,tx_pcap=updates.pcap```


