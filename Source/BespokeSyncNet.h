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
//  BespokeSyncNet.h
//
//  TCP transport for bespokesync: framed messages, ordered delivery, and chunked bulk transfers
//  so that large payloads (sample data, full sessions) don't block cursors and clock sync.
//

#pragma once

#include "juce_core/juce_core.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace BespokeSyncNet
{
   //this machine's tailscale IPv4 address, or empty if tailscale isn't connected
   std::string FindTailscaleAddress();

   constexpr int kProtocolVersion = 1;

   enum class MsgType : uint8_t
   {
      //unordered: delivered as soon as they arrive
      Ping = 1,
      Pong,
      Anchor,
      Cursor,
      Chunk,

      //ordered: delivered in the order they were sent
      Hello = 32,
      Welcome,
      Reject,
      PeerList,
      SetUsername,
      FullSession,
      ModuleCreate,
      ModuleDelete,
      ModuleRename,
      ControlState,
      ModulePosition,
      CableState,
      SaveData,
      ModuleSnapshotData,
      ModuleFullState,
      ButtonPress,
      Note
   };

   inline bool IsOrdered(MsgType type) { return (uint8_t)type >= (uint8_t)MsgType::Hello; }

   struct Message
   {
      MsgType mType{ MsgType::Ping };
      juce::MemoryBlock mPayload;
      double mReceivedMs{ 0 }; //local clock (juce::Time::getMillisecondCounterHiRes) when it fully arrived
   };

   //payload helpers
   class Writer
   {
   public:
      Writer()
      : mStream(mBlock, false)
      {}
      Writer& Int(int v)
      {
         mStream.writeInt(v);
         return *this;
      }
      Writer& Int64(juce::int64 v)
      {
         mStream.writeInt64(v);
         return *this;
      }
      Writer& Float(float v)
      {
         mStream.writeFloat(v);
         return *this;
      }
      Writer& Double(double v)
      {
         mStream.writeDouble(v);
         return *this;
      }
      Writer& Bool(bool v)
      {
         mStream.writeBool(v);
         return *this;
      }
      Writer& String(const std::string& v)
      {
         mStream.writeInt((int)v.size());
         mStream.write(v.data(), v.size());
         return *this;
      }
      Writer& Blob(const juce::MemoryBlock& v)
      {
         mStream.writeInt((int)v.getSize());
         mStream.write(v.getData(), v.getSize());
         return *this;
      }
      juce::MemoryBlock Finish()
      {
         mStream.flush();
         return juce::MemoryBlock(mStream.getData(), mStream.getDataSize());
      }

   private:
      juce::MemoryBlock mBlock;
      juce::MemoryOutputStream mStream;
   };

   class Reader
   {
   public:
      explicit Reader(const juce::MemoryBlock& block)
      : mStream(block, false)
      {}
      int Int() { return Ok(4) ? mStream.readInt() : 0; }
      juce::int64 Int64() { return Ok(8) ? mStream.readInt64() : 0; }
      float Float() { return Ok(4) ? mStream.readFloat() : 0; }
      double Double() { return Ok(8) ? mStream.readDouble() : 0; }
      bool Bool() { return Ok(1) ? mStream.readBool() : false; }
      std::string String()
      {
         int size = Int();
         if (size <= 0 || !Ok(size))
            return "";
         std::string ret((size_t)size, '\0');
         mStream.read(ret.data(), size);
         return ret;
      }
      juce::MemoryBlock Blob()
      {
         int size = Int();
         if (size <= 0 || !Ok(size))
            return {};
         juce::MemoryBlock ret((size_t)size);
         mStream.read(ret.getData(), size);
         return ret;
      }
      bool Failed() const { return mFailed; }

   private:
      bool Ok(juce::int64 bytes)
      {
         if (mFailed || mStream.getNumBytesRemaining() < bytes)
         {
            mFailed = true;
            return false;
         }
         return true;
      }
      juce::MemoryInputStream mStream;
      bool mFailed{ false };
   };

   class Connection
   {
   public:
      Connection(std::unique_ptr<juce::StreamingSocket> socket, std::string remoteAddress);
      ~Connection();

      void Start();
      void Close();
      bool IsAlive() const { return mAlive.load(); }

      void Send(MsgType type, const juce::MemoryBlock& payload);
      bool PopIncoming(Message& out);

      //when set, pings are answered straight from the reader thread, so clock sync isn't skewed by the main thread's frame time
      void SetAnswerPings(bool answer) { mAnswerPings = answer; }

      const std::string& GetRemoteAddress() const { return mRemoteAddress; }
      size_t GetPendingBulkBytes();

      //session bookkeeping, main thread only
      int mPeerId{ -1 };
      std::string mUsername;
      bool mJoined{ false };

   private:
      struct Frame
      {
         MsgType mType;
         uint32_t mSeq; //0 = unordered
         juce::MemoryBlock mPayload;
      };
      struct BulkTransfer
      {
         uint32_t mId{ 0 };
         juce::MemoryBlock mData; //serialized inner frame
         size_t mOffset{ 0 };
      };

      void ReadLoop();
      void WriteLoop();
      bool ReadExact(void* dest, int size);
      bool WriteExact(const void* src, size_t size);
      static juce::MemoryBlock SerializeFrame(MsgType type, uint32_t seq, const juce::MemoryBlock& payload);
      bool WriteFrame(MsgType type, uint32_t seq, const juce::MemoryBlock& payload);
      void HandleFrame(MsgType type, uint32_t seq, juce::MemoryBlock&& payload, double receivedMs);
      void Deliver(MsgType type, juce::MemoryBlock&& payload, double receivedMs);

      std::unique_ptr<juce::StreamingSocket> mSocket;
      std::string mRemoteAddress;
      std::thread mReaderThread;
      std::thread mWriterThread;
      std::atomic<bool> mAlive{ true };
      std::atomic<bool> mAnswerPings{ false };

      std::mutex mOutMutex;
      std::condition_variable mOutCondition;
      std::deque<Frame> mPriorityQueue;
      std::deque<BulkTransfer> mBulkQueue;
      uint32_t mNextOutSeq{ 1 };
      uint32_t mNextBulkId{ 1 };

      std::mutex mInMutex;
      std::deque<Message> mIncoming;

      //reader thread only
      uint32_t mNextInSeq{ 1 };
      std::map<uint32_t, Message> mOutOfOrder;
      std::map<uint32_t, juce::MemoryBlock> mPartialTransfers;
   };

   class Listener
   {
   public:
      ~Listener();
      bool Start(int port);
      void Stop();
      bool IsListening() const { return mListening; }
      int GetPort() const { return mPort; }
      std::vector<std::unique_ptr<Connection>> TakeNewConnections();

   private:
      void AcceptLoop();

      juce::StreamingSocket mSocket;
      std::thread mThread;
      std::atomic<bool> mListening{ false };
      std::atomic<bool> mStopping{ false };
      int mPort{ 0 };
      std::mutex mMutex;
      std::vector<std::unique_ptr<Connection>> mNewConnections;
   };

   //connects on a background thread, so a slow or unreachable host doesn't freeze the ui.
   //a connect attempt can't be interrupted, so nothing ever waits for one: starting another attempt
   //or cancelling abandons it, and its thread cleans up after itself when the connect gives up
   class Connector
   {
   public:
      ~Connector();
      void Start(std::string host, int port);
      void Cancel();
      //returns the connection once, after it succeeds. on failure, returns nullptr and fills error
      std::unique_ptr<Connection> TakeResult(std::string& error, bool& finished);

   private:
      struct Attempt
      {
         std::mutex mMutex;
         bool mAbandoned{ false };
         bool mFinished{ false };
         std::unique_ptr<Connection> mResult;
         std::string mError;
      };

      std::shared_ptr<Attempt> mAttempt;
   };
}
