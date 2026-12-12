#ifndef RECORDERTHREAD_H
#define RECORDERTHREAD_H

#include <QObject>
#include <QFile>
#include <QMutex>
#include <QQueue>
#include <atomic>
#include <limits>
#include "interfaces/iqrtspstream.h"
#include "interfaces/recfileinfo.h"

/**
* @brief Получаем кадры и пишем в файл
*/
class RecorderThread: public QObject
{
  Q_OBJECT
public:
  explicit RecorderThread();
  ~RecorderThread();
  bool isRecording() const { return _recording.load(); }
  size_t fileSize(quint64 id, size_t fallback) const { return id==_fileId.load()? _fileSize.load() : fallback; }
  TRecFileInfo fileInfo() const;


signals:
  void errored();

public slots:
  void setSource(NS_RSTP::IQRTSPStream *streamer, const QList<QByteArray> &parameters);
  bool setRecFileInfo(TRecFileInfo recFileInfo);

  void onStarted();
  void onStopped();
  void onNewFrameAvaliable(QSharedPointer<IRTPPacket> packet);

private slots:
  void processPendingPackets();
  void processNewFrame(QSharedPointer<IRTPPacket> packet);

protected:
  bool writeToOutFile(const QByteArray &data);
  bool writeToOutFile(uint8_t data);
  bool writeToOutFile(const uint8_t *data, size_t dataSize);

private:
  void closeOutFile();
  bool acceptFU(const IRTPPacket &packet, bool start);
  void clearPendingPackets(bool invalidateSource =false);
  void enqueuePacket(QSharedPointer<IRTPPacket> packet, quint64 generation);

  QMutex _queueMutex;
  QQueue<QSharedPointer<IRTPPacket>> _pendingPackets;
  quint64 _pendingBytes =0;
  quint64 _sourceGeneration =0;
  quint64 _droppedPackets =0;
  bool _processingScheduled =false;
  static constexpr quint64 MaxPendingBytes =16*1024*1024;
  static constexpr int MaxPendingPackets =8192;
  std::atomic_bool _recording{false};
  QMetaObject::Connection _streamConnection;
  QList<QByteArray> _parameterSets;
  TRecFileInfo _recFileInfo;
  std::atomic<quint64> _fileId{std::numeric_limits<quint64>::max()};
  std::atomic<size_t> _fileSize{0};
  QFile *_outFile =nullptr;
  QByteArray _frame;
  uint16_t _nextSequence =0;
  uint32_t _frameTimestamp =0;
  bool _hasFirstIDRFrame =false;
};

#endif // RECORDERTHREAD_H
