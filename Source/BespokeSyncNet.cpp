/**
    bespoke synth, a software modular synthesizer
    Copyright (C) 2026 Ryan Challinor (contact: awwbees@gmail.com)

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
**/
//
//  BespokeSyncNet.cpp
//

#include "BespokeSyncNet.h"

#if !JUCE_WINDOWS
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#endif

using namespace BespokeSyncNet;

namespace
{
   //tailscale hands out IPv4 addresses in 100.64.0.0/10. cellular carriers use that same range for
   //carrier-grade NAT, so the range alone isn't enough to tell a tailscale interface apart
   bool IsTailscaleIPv4(const juce::IPAddress& address)
   {
      return !address.isIPv6 && address.address[0] == 100 && (address.address[1] & 0xC0) == 64;
   }
}

std::string BespokeSyncNet::FindTailscaleAddress()
{
#if JUCE_WINDOWS
   //windows doesn't put phones on cellular directly, so the address range is a good enough signal
   juce::Array<juce::IPAddress> addresses;
   juce::IPAddress::findAllAddresses(addresses, false);
   for (const auto& address : addresses)
   {
      if (IsTailscaleIPv4(address))
         return address.toString().toStdString();
   }
   return "";
#else
   //find the interface that also has tailscale's own IPv6 prefix (fd7a:115c:a1e0::/48), or is named after tailscale (linux's tailscale0)
   struct ifaddrs* interfaces = nullptr;
   if (getifaddrs(&interfaces) != 0)
      return "";

   std::map<std::string, std::string> candidates; //interface name -> IPv4 in the tailscale range
   std::set<std::string> tailscaleInterfaces;
   for (struct ifaddrs* entry = interfaces; entry != nullptr; entry = entry->ifa_next)
   {
      if (entry->ifa_addr == nullptr || entry->ifa_name == nullptr || (entry->ifa_flags & IFF_UP) == 0)
         continue;
      std::string name = entry->ifa_name;
      if (entry->ifa_addr->sa_family == AF_INET)
      {
         auto* addr = reinterpret_cast<struct sockaddr_in*>(entry->ifa_addr);
         juce::IPAddress address(juce::ByteOrder::swapIfLittleEndian((juce::uint32)addr->sin_addr.s_addr));
         if (IsTailscaleIPv4(address) && candidates.count(name) == 0)
            candidates[name] = address.toString().toStdString();
         if (juce::String(name).containsIgnoreCase("tailscale"))
            tailscaleInterfaces.insert(name);
      }
      else if (entry->ifa_addr->sa_family == AF_INET6)
      {
         auto* addr = reinterpret_cast<struct sockaddr_in6*>(entry->ifa_addr);
         const uint8_t* bytes = addr->sin6_addr.s6_addr;
         if (bytes[0] == 0xfd && bytes[1] == 0x7a && bytes[2] == 0x11 && bytes[3] == 0x5c && bytes[4] == 0xa1 && bytes[5] == 0xe0)
            tailscaleInterfaces.insert(name);
      }
   }
   freeifaddrs(interfaces);

   for (const auto& candidate : candidates)
   {
      if (tailscaleInterfaces.count(candidate.first) > 0)
         return candidate.second;
   }
   return "";
#endif
}

namespace
{
   constexpr size_t kChunkSize = 32 * 1024;
   constexpr uint32_t kMaxFrameSize = 64 * 1024 * 1024; //sanity limit for a single frame
   constexpr size_t kMaxTransferSize = 1024ull * 1024 * 1024;
   constexpr int kFrameHeaderSize = 4 + 1 + 4; //length, type, sequence

   double NowMs()
   {
      return juce::Time::getMillisecondCounterHiRes();
   }

   void WriteUint32(uint8_t* dest, uint32_t v)
   {
      dest[0] = (uint8_t)(v & 0xff);
      dest[1] = (uint8_t)((v >> 8) & 0xff);
      dest[2] = (uint8_t)((v >> 16) & 0xff);
      dest[3] = (uint8_t)((v >> 24) & 0xff);
   }

   uint32_t ReadUint32(const uint8_t* src)
   {
      return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
   }
}

Connection::Connection(std::unique_ptr<juce::StreamingSocket> socket, std::string remoteAddress)
: mSocket(std::move(socket))
, mRemoteAddress(std::move(remoteAddress))
{
}

Connection::~Connection()
{
   Close();
   if (mReaderThread.joinable())
      mReaderThread.join();
   if (mWriterThread.joinable())
      mWriterThread.join();
}

void Connection::Start()
{
   mReaderThread = std::thread([this]
                               {
                                  ReadLoop();
                               });
   mWriterThread = std::thread([this]
                               {
                                  WriteLoop();
                               });
}

void Connection::Close()
{
   bool wasAlive = mAlive.exchange(false);
   {
      std::lock_guard<std::mutex> lock(mOutMutex);
      mOutCondition.notify_all();
   }
   if (wasAlive && mSocket != nullptr)
      mSocket->close();
}

void Connection::Send(MsgType type, const juce::MemoryBlock& payload)
{
   if (!mAlive)
      return;

   std::lock_guard<std::mutex> lock(mOutMutex);
   uint32_t seq = IsOrdered(type) ? mNextOutSeq++ : 0;
   if (payload.getSize() > kChunkSize)
   {
      BulkTransfer transfer;
      transfer.mId = mNextBulkId++;
      transfer.mData = SerializeFrame(type, seq, payload);
      mBulkQueue.push_back(std::move(transfer));
   }
   else
   {
      mPriorityQueue.push_back({ type, seq, payload });
   }
   mOutCondition.notify_all();
}

bool Connection::PopIncoming(Message& out)
{
   std::lock_guard<std::mutex> lock(mInMutex);
   if (mIncoming.empty())
      return false;
   out = std::move(mIncoming.front());
   mIncoming.pop_front();
   return true;
}

size_t Connection::GetPendingBulkBytes()
{
   std::lock_guard<std::mutex> lock(mOutMutex);
   size_t total = 0;
   for (const auto& transfer : mBulkQueue)
      total += transfer.mData.getSize() - transfer.mOffset;
   return total;
}

juce::MemoryBlock Connection::SerializeFrame(MsgType type, uint32_t seq, const juce::MemoryBlock& payload)
{
   juce::MemoryBlock frame(kFrameHeaderSize + payload.getSize());
   uint8_t* data = (uint8_t*)frame.getData();
   WriteUint32(data, (uint32_t)(1 + 4 + payload.getSize()));
   data[4] = (uint8_t)type;
   WriteUint32(data + 5, seq);
   if (payload.getSize() > 0)
      memcpy(data + kFrameHeaderSize, payload.getData(), payload.getSize());
   return frame;
}

bool Connection::WriteExact(const void* src, size_t size)
{
   const char* data = (const char*)src;
   size_t written = 0;
   while (written < size)
   {
      int result = mSocket->write(data + written, (int)(size - written));
      if (result <= 0)
         return false;
      written += (size_t)result;
   }
   return true;
}

bool Connection::WriteFrame(MsgType type, uint32_t seq, const juce::MemoryBlock& payload)
{
   juce::MemoryBlock frame = SerializeFrame(type, seq, payload);
   return WriteExact(frame.getData(), frame.getSize());
}

void Connection::WriteLoop()
{
   while (mAlive)
   {
      Frame frame;
      bool haveFrame = false;
      bool haveChunk = false;
      juce::MemoryBlock chunkPayload;
      {
         std::unique_lock<std::mutex> lock(mOutMutex);
         mOutCondition.wait(lock, [this]
                            {
                               return !mAlive || !mPriorityQueue.empty() || !mBulkQueue.empty();
                            });
         if (!mAlive)
            break;

         if (!mPriorityQueue.empty())
         {
            frame = std::move(mPriorityQueue.front());
            mPriorityQueue.pop_front();
            haveFrame = true;
         }
         else if (!mBulkQueue.empty())
         {
            BulkTransfer& transfer = mBulkQueue.front();
            size_t remaining = transfer.mData.getSize() - transfer.mOffset;
            size_t size = std::min(remaining, kChunkSize);
            Writer writer;
            writer.Int((int)transfer.mId);
            writer.Int((int)transfer.mData.getSize());
            writer.Int((int)transfer.mOffset);
            juce::MemoryBlock slice((const char*)transfer.mData.getData() + transfer.mOffset, size);
            writer.Blob(slice);
            chunkPayload = writer.Finish();
            transfer.mOffset += size;
            if (transfer.mOffset >= transfer.mData.getSize())
               mBulkQueue.pop_front();
            haveChunk = true;
         }
      }

      bool ok = true;
      if (haveFrame)
         ok = WriteFrame(frame.mType, frame.mSeq, frame.mPayload);
      else if (haveChunk)
         ok = WriteFrame(MsgType::Chunk, 0, chunkPayload);

      if (!ok)
      {
         Close();
         break;
      }
   }
}

bool Connection::ReadExact(void* dest, int size)
{
   char* data = (char*)dest;
   int read = 0;
   while (read < size)
   {
      int result = mSocket->read(data + read, size - read, true);
      if (result <= 0)
         return false;
      read += result;
   }
   return true;
}

void Connection::ReadLoop()
{
   while (mAlive)
   {
      uint8_t header[kFrameHeaderSize];
      if (!ReadExact(header, kFrameHeaderSize))
         break;
      uint32_t length = ReadUint32(header);
      if (length < 5 || length > kMaxFrameSize)
         break;
      MsgType type = (MsgType)header[4];
      uint32_t seq = ReadUint32(header + 5);
      juce::MemoryBlock payload(length - 5);
      if (length > 5 && !ReadExact(payload.getData(), (int)(length - 5)))
         break;
      HandleFrame(type, seq, std::move(payload), NowMs());
   }

   Close();
}

void Connection::HandleFrame(MsgType type, uint32_t seq, juce::MemoryBlock&& payload, double receivedMs)
{
   if (type == MsgType::Chunk)
   {
      Reader reader(payload);
      uint32_t id = (uint32_t)reader.Int();
      size_t total = (size_t)(uint32_t)reader.Int();
      size_t offset = (size_t)(uint32_t)reader.Int();
      juce::MemoryBlock slice = reader.Blob();
      if (reader.Failed() || total > kMaxTransferSize || offset + slice.getSize() > total)
         return;
      juce::MemoryBlock& transfer = mPartialTransfers[id];
      if (transfer.getSize() != total)
         transfer.setSize(total, true);
      transfer.copyFrom(slice.getData(), (int)offset, slice.getSize());
      if (offset + slice.getSize() == total)
      {
         juce::MemoryBlock whole = std::move(transfer);
         mPartialTransfers.erase(id);
         if (whole.getSize() < kFrameHeaderSize)
            return;
         const uint8_t* data = (const uint8_t*)whole.getData();
         MsgType innerType = (MsgType)data[4];
         uint32_t innerSeq = ReadUint32(data + 5);
         juce::MemoryBlock innerPayload(data + kFrameHeaderSize, whole.getSize() - kFrameHeaderSize);
         HandleFrame(innerType, innerSeq, std::move(innerPayload), receivedMs);
      }
      return;
   }

   if (type == MsgType::Ping && mAnswerPings)
   {
      Reader reader(payload);
      double sentMs = reader.Double();
      Writer writer;
      writer.Double(sentMs);
      writer.Double(receivedMs);
      Send(MsgType::Pong, writer.Finish());
      return;
   }

   if (seq == 0)
   {
      Deliver(type, std::move(payload), receivedMs);
      return;
   }

   if (seq != mNextInSeq)
   {
      mOutOfOrder[seq] = Message{ type, std::move(payload), receivedMs };
      return;
   }

   Deliver(type, std::move(payload), receivedMs);
   ++mNextInSeq;
   for (auto it = mOutOfOrder.find(mNextInSeq); it != mOutOfOrder.end(); it = mOutOfOrder.find(mNextInSeq))
   {
      Deliver(it->second.mType, std::move(it->second.mPayload), it->second.mReceivedMs);
      mOutOfOrder.erase(it);
      ++mNextInSeq;
   }
}

void Connection::Deliver(MsgType type, juce::MemoryBlock&& payload, double receivedMs)
{
   std::lock_guard<std::mutex> lock(mInMutex);
   mIncoming.push_back(Message{ type, std::move(payload), receivedMs });
}

//////////////////////////////////////////////////////////////////////////

Listener::~Listener()
{
   Stop();
}

bool Listener::Start(int port)
{
   Stop();
   mStopping = false;
   if (!mSocket.createListener(port))
      return false;
   mPort = port;
   mListening = true;
   mThread = std::thread([this]
                         {
                            AcceptLoop();
                         });
   return true;
}

void Listener::Stop()
{
   mStopping = true;
   if (mListening)
      mSocket.close();
   if (mThread.joinable())
      mThread.join();
   mListening = false;
   std::lock_guard<std::mutex> lock(mMutex);
   mNewConnections.clear();
}

void Listener::AcceptLoop()
{
   while (!mStopping)
   {
      juce::StreamingSocket* socket = mSocket.waitForNextConnection();
      if (socket == nullptr)
      {
         if (mStopping || !mSocket.isConnected())
            break;
         continue;
      }
      if (mStopping)
      {
         delete socket;
         break;
      }
      std::string address = socket->getHostName().toStdString();
      auto connection = std::make_unique<Connection>(std::unique_ptr<juce::StreamingSocket>(socket), address);
      connection->Start();
      std::lock_guard<std::mutex> lock(mMutex);
      mNewConnections.push_back(std::move(connection));
   }
   mListening = false;
}

std::vector<std::unique_ptr<Connection>> Listener::TakeNewConnections()
{
   std::lock_guard<std::mutex> lock(mMutex);
   std::vector<std::unique_ptr<Connection>> ret = std::move(mNewConnections);
   mNewConnections.clear();
   return ret;
}

//////////////////////////////////////////////////////////////////////////

Connector::~Connector()
{
   Cancel();
}

void Connector::Start(std::string host, int port)
{
   Cancel();

   auto attempt = std::make_shared<Attempt>();
   mAttempt = attempt;
   //the thread holds its own reference to the attempt, so it can outlive this connector
   std::thread([attempt, host, port]
               {
                  auto socket = std::make_unique<juce::StreamingSocket>();
                  bool ok = socket->connect(host, port, 5000);
                  std::lock_guard<std::mutex> lock(attempt->mMutex);
                  if (attempt->mAbandoned)
                     return; //nobody wants this connection anymore, the socket closes as it goes out of scope
                  if (ok)
                  {
                     attempt->mResult = std::make_unique<Connection>(std::move(socket), host);
                     attempt->mResult->Start();
                  }
                  else
                  {
                     attempt->mError = "couldn't connect to " + host + ":" + std::to_string(port);
                  }
                  attempt->mFinished = true;
               })
   .detach();
}

void Connector::Cancel()
{
   if (mAttempt == nullptr)
      return;

   std::unique_ptr<Connection> unwanted;
   {
      std::lock_guard<std::mutex> lock(mAttempt->mMutex);
      mAttempt->mAbandoned = true;
      unwanted = std::move(mAttempt->mResult);
   }
   if (unwanted != nullptr)
      unwanted->Close();
   mAttempt.reset();
}

std::unique_ptr<Connection> Connector::TakeResult(std::string& error, bool& finished)
{
   finished = false;
   if (mAttempt == nullptr)
      return nullptr;

   std::unique_ptr<Connection> result;
   {
      std::lock_guard<std::mutex> lock(mAttempt->mMutex);
      if (!mAttempt->mFinished)
         return nullptr;
      error = mAttempt->mError;
      result = std::move(mAttempt->mResult);
   }
   finished = true;
   mAttempt.reset();
   return result;
}
