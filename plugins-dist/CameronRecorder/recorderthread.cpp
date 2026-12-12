#include "recorderthread.h"
#include "interfaces/irtppacketh264unitfu.h"
#include "interfaces/irtppacketh265unitfu.h"
#include "interfaces/iqrtspstream.h"
#include <QDebug>
#include <QMutexLocker>

const QByteArray NAL_DELEMITER =QByteArrayLiteral("\x00\x00\x00\x01");

constexpr uint8_t H265_IDR_W_RADL =19;
constexpr uint8_t H265_IDR_N_LP =20;
constexpr uint8_t H265_CRA_NUT =21;

bool isH265KeyFrame(uint8_t nalType)
{
  return nalType==H265_IDR_W_RADL || nalType==H265_IDR_N_LP || nalType==H265_CRA_NUT;
}

void appendH265NALHeader(QByteArray &frame, uint16_t nalHeader)
{
  frame.append(static_cast<char>((nalHeader&0xff00)>>8));
  frame.append(static_cast<char>(nalHeader&0x00ff));
}

void appendH265ReconstructedFUHeader(QByteArray &frame, const IRTPPacketH265UnitFU *packH265FU)
{
  const QByteArray &packetData =packH265FU->data();
  const qsizetype fuIndicatorStart =packH265FU->payloadStart()-3;
  const uint8_t nalHeaderFirstByte =static_cast<uint8_t>(packetData[fuIndicatorStart]);
  const uint8_t nalHeaderSecondByte =static_cast<uint8_t>(packetData[fuIndicatorStart+1]);
  const uint8_t nalType =packH265FU->fuType();

  frame.append(static_cast<char>((nalHeaderFirstByte&0x81) | ((nalType&0x3f)<<1)));
  frame.append(static_cast<char>(nalHeaderSecondByte));
}

void appendRTPPayload(QByteArray &frame, const IRTPPacket *packet, qsizetype payloadStart)
{
  const QByteArray &packetData =packet->data();
  if ( payloadStart>=packetData.size() ) { return; }
  const qsizetype padding =packet->hasPadding()? static_cast<uint8_t>(packetData.back()) : 0;
  const qsizetype payloadSize =packetData.size()-payloadStart-padding;
  if ( payloadSize<=0 ) { return; }
  frame.append(packetData.constData()+payloadStart, payloadSize);
}

RecorderThread::RecorderThread(): QObject(nullptr)
{

}

RecorderThread::~RecorderThread()
{

}

/**
* @brief Подключаем источник пакетов и сохраняем параметры кодека в потоке записи.
*/
void RecorderThread::setSource(NS_RSTP::IQRTSPStream *streamer, const QList<QByteArray> &parameters)
{
  onStopped();
  _parameterSets =parameters;
  quint64 generation;
  {
    QMutexLocker lock(&_queueMutex);
    generation =_sourceGeneration;
  }
  _streamConnection =connect(streamer, &NS_RSTP::IQRTSPStream::newPacketAvaliable, this, [this, generation](QSharedPointer<IRTPPacket> packet){ enqueuePacket(packet, generation); }, Qt::DirectConnection);
}

TRecFileInfo RecorderThread::fileInfo() const
{
  TRecFileInfo info =_recFileInfo;
  info.size =_fileSize.load();
  return info;
}

/**
* @brief Задают новый файл для записи
* @param recFileInfo
* @return
*/
bool RecorderThread::setRecFileInfo(TRecFileInfo recFileInfo)
{
  if ( recFileInfo.path.isEmpty() ) { return false; }
  const bool recording =_recording.exchange(false);
  clearPendingPackets();
  if ( _outFile==nullptr ) { _outFile =new QFile(this); }
  else { closeOutFile(); }
  _outFile->setFileName(recFileInfo.path);
  //-- Без внутреннего буфера ошибки записи видны сразу, а размер учитывает принятые байты
  if ( !_outFile->open(QIODevice::WriteOnly | QIODevice::Unbuffered | (recFileInfo.size==0? QIODevice::Truncate : QIODevice::Append)) ) { qWarning()<<"Unable open recording file"<<_outFile->fileName()<<_outFile->errorString(); return false; }
  _recFileInfo =recFileInfo;
  _fileSize =recFileInfo.size;
  _fileId =recFileInfo.id;
  _hasFirstIDRFrame =false;
  _frame.clear();
  for (const QByteArray &parameterSet : _parameterSets) {
    writeToOutFile(NAL_DELEMITER);
    writeToOutFile(parameterSet);
  }
  _recording =recording;
  return true;
}

/**
* @brief Поток запущен
*/
void RecorderThread::onStarted()
{
  if ( !_streamConnection || _outFile==nullptr || !_outFile->isOpen() ) { emit errored(); return; }
  _frame.clear();
  _hasFirstIDRFrame =false;
  _recording =true;
}

void RecorderThread::onStopped()
{
  _recording =false;
  disconnect(_streamConnection);
  clearPendingPackets(true);
  closeOutFile();
  _frame.clear();
  _hasFirstIDRFrame =false;
}

void RecorderThread::closeOutFile()
{
  if ( _outFile==nullptr || !_outFile->isOpen() ) { return; }
  if ( !_outFile->flush() ) {
    qWarning()<<"Unable flush recording file"<<_outFile->fileName()<<_outFile->errorString();
  }
  _outFile->close();
}

/**
* @brief Есть новый кадр от потока камеры
* @details Очередь ограничена по байтам и количеству пакетов
* @note Вызывается из потока камеры - запись выполняется только в потоке регистратора
*/
void RecorderThread::onNewFrameAvaliable(QSharedPointer<IRTPPacket> packet)
{
  quint64 generation;
  {
    QMutexLocker lock(&_queueMutex);
    generation =_sourceGeneration;
  }
  enqueuePacket(packet, generation);
}

void RecorderThread::clearPendingPackets(bool invalidateSource)
{
  QMutexLocker lock(&_queueMutex);
  if ( invalidateSource ) { ++_sourceGeneration; }
  _pendingPackets.clear();
  _pendingBytes =0;
  _droppedPackets =0;
  //-- Уже поставленное уведомление остаётся действительным и обслужит новую очередь
}

void RecorderThread::enqueuePacket(QSharedPointer<IRTPPacket> packet, quint64 generation)
{
  if ( packet.isNull() ) { return; }
  QMutexLocker lock(&_queueMutex);
  if ( !_recording || generation!=_sourceGeneration ) { return; }
  const quint64 size =packet->data().size();
  if ( size>MaxPendingBytes || _pendingBytes+size>MaxPendingBytes || _pendingPackets.size()>=MaxPendingPackets ) {
    ++_droppedPackets;
    return;
  }
  _pendingPackets.enqueue(packet);
  _pendingBytes +=size;
  if ( !_processingScheduled ) {
    _processingScheduled =true;
    QMetaObject::invokeMethod(this, &RecorderThread::processPendingPackets, Qt::QueuedConnection);
  }
}

void RecorderThread::processPendingPackets()
{
  QQueue<QSharedPointer<IRTPPacket>> batch;
  quint64 dropped;
  {
    QMutexLocker lock(&_queueMutex);
    dropped =_droppedPackets;
    _droppedPackets =0;
    for (int i=0; i<256 && !_pendingPackets.isEmpty(); ++i) {
      auto packet =_pendingPackets.dequeue();
      _pendingBytes -=packet->data().size();
      batch.enqueue(packet);
    }
  }
  if ( dropped ) { qWarning()<<"Recording queue overflow; dropped RTP packets:"<<dropped; }
  for (const auto &packet : batch) {
    processNewFrame(packet);
  }
  {
    QMutexLocker lock(&_queueMutex);
    if ( _pendingPackets.isEmpty() ) { _processingScheduled =false; }
    else { QMetaObject::invokeMethod(this, &RecorderThread::processPendingPackets, Qt::QueuedConnection); }
  }
}

/**
* @brief Проверка части в зависимости от остальных
* @details Что бы при пропуске стартового последующие части не склеились с предыдущим
* @param packet
* @param start
* @return
*/
bool RecorderThread::acceptFU(const IRTPPacket &packet, bool start)
{
  if ( start ) {
    _frame.clear();
    _frameTimestamp =packet.timestamp();
  }
  else if ( _frame.isEmpty() || packet.sequence()!=_nextSequence || packet.timestamp()!=_frameTimestamp ) {
    _frame.clear();
    return false;
  }

  _nextSequence =static_cast<uint16_t>(packet.sequence()+1);
  return true;
}

/**
* @brief Обрабатываем кадр
* @param packet
*/
void RecorderThread::processNewFrame(QSharedPointer<IRTPPacket> packet)
{
  if ( !_recording || _outFile==nullptr || !_outFile->isOpen() ) { return; }

  switch (packet->payloadType()) {
    case IRTPPacket::PT_H264: {
      IRTPPacketH264 *packH264 =dynamic_cast<IRTPPacketH264 *>(packet.data());

      //-- Сами данные фрейма
      switch (packH264->nalType()) {
        case IRTPPacketH264::FU_A:
        case IRTPPacketH264::FU_B: { //-- Фрейм разбит на несколько частей
          IRTPPacketH264UnitFU *packH264FU =dynamic_cast<IRTPPacketH264UnitFU *>(packet.data());
          //-- Если у нас ещё не было IDR фрейма, то подождём, перед началом записи
          if ( !_hasFirstIDRFrame && packH264FU->fuType()!=IRTPPacketH264::IDR ) { _frame.clear(); break; }
          if ( !acceptFU(*packH264FU, packH264FU->fuPart()==IRTPPacketH264UnitFU::FU_START) ) { break; }
          //-- Собираем и пишем конечный фрейм целиком, игноря ошибочные
          switch (packH264FU->fuPart()) {
            case IRTPPacketH264UnitFU::FU_START: {
              _frame.append(packH264FU->NAL_DELEMITER);
              _frame.append(packH264FU->nalHeader());
              _frame.append((const char *)packH264FU->payloadData(), packH264FU->payloadLength());
              break;
            }
            case IRTPPacketH264UnitFU::FU_MIDDLE: {
              _frame.append((const char *)packH264FU->payloadData(), packH264FU->payloadLength());
              break;
            }
            case IRTPPacketH264UnitFU::FU_END: {
              _frame.append((const char *)packH264FU->payloadData(), packH264FU->payloadLength());
              writeToOutFile(_frame);
              _frame.clear();
              _hasFirstIDRFrame =true;
              break;
            }
            default: {
              break;
            }
          }
          break;
        }
        default: { //-- Остальные типы фреймов пишем как есть
          _frame.clear();
          //-- Если у нас ещё не было IDR фрейма, то подождём, перед началом записи
          if ( !_hasFirstIDRFrame && packH264->nalType()!=IRTPPacketH264::IDR ) { break; }
          else { _hasFirstIDRFrame =true; }
          //-- Пишем фреймы
          _frame.append(packH264->NAL_DELEMITER);
          _frame.append(packH264->nalHeader());
          _frame.append((const char *)packH264->payloadData(), packH264->payloadLength());
          writeToOutFile(_frame);
          _frame.clear();
          break;
        }
      }

      break;
    }
    case IRTPPacket::PT_H265: {
      IRTPPacketH265 *packH265 =dynamic_cast<IRTPPacketH265 *>(packet.data());
      if ( packH265==nullptr ) { break; }

      switch (packH265->nalType()) {
        case IRTPPacketH265::FU: {
          IRTPPacketH265UnitFU *packH265FU =dynamic_cast<IRTPPacketH265UnitFU *>(packet.data());
          if ( packH265FU==nullptr ) { break; }
          if ( !_hasFirstIDRFrame && !isH265KeyFrame(packH265FU->fuType()) ) { _frame.clear(); break; }
          if ( !acceptFU(*packH265FU, packH265FU->fuPart()==IRTPPacketH265UnitFU::FU_START) ) { break; }

          switch (packH265FU->fuPart()) {
            case IRTPPacketH265UnitFU::FU_START: {
              _frame.append(packH265FU->NAL_DELEMITER);
              appendH265ReconstructedFUHeader(_frame, packH265FU);
              appendRTPPayload(_frame, packH265FU, packH265FU->payloadStart());
              break;
            }
            case IRTPPacketH265UnitFU::FU_MIDDLE: {
              appendRTPPayload(_frame, packH265FU, packH265FU->payloadStart());
              break;
            }
            case IRTPPacketH265UnitFU::FU_END: {
              appendRTPPayload(_frame, packH265FU, packH265FU->payloadStart());
              writeToOutFile(_frame);
              _frame.clear();
              _hasFirstIDRFrame =true;
              break;
            }
            default: {
              break;
            }
          }
          break;
        }
        default: {
          _frame.clear();
          if ( !_hasFirstIDRFrame && !isH265KeyFrame(packH265->nalType()) ) { break; }
          else { _hasFirstIDRFrame =true; }

          _frame.append(packH265->NAL_DELEMITER);
          appendH265NALHeader(_frame, packH265->nalHeader());
          appendRTPPayload(_frame, packH265, packH265->payloadStart());
          writeToOutFile(_frame);
          _frame.clear();
          break;
        }
      }
      break;
    }
    default: { _frame.clear(); qDebug()<<"UNKNOWN TYPE"<<packet->payloadType(); break; }
  }

}

/**
* @brief Пишем в файл QByteArray
* @param data
* @return
*/
bool RecorderThread::writeToOutFile(const QByteArray &data)
{
  return writeToOutFile(reinterpret_cast<const uint8_t*>(data.constData()), data.size());
}

/**
* @brief Пишем в файл один байт
* @param data
* @return
*/
bool RecorderThread::writeToOutFile(uint8_t data)
{
  return writeToOutFile(&data, 1);
}

/**
* @brief Пишем в файл массив байт
* @param data
* @param dataSize
* @return
*/
bool RecorderThread::writeToOutFile(const uint8_t *data, size_t dataSize)
{
  if ( _outFile==nullptr || data==nullptr ) { return false; }
  const qint64 written =_outFile->write(reinterpret_cast<const char*>(data), dataSize);
  if ( written>0 ) { _fileSize +=static_cast<size_t>(written); }
  if ( written<0 || static_cast<size_t>(written)!=dataSize ) { qWarning()<<"Unable write recording file"<<_outFile->fileName()<<"written:"<<written<<"expected:"<<dataSize<<_outFile->errorString(); return false; }
  return true;
}
