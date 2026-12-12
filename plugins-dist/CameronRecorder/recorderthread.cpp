#include "recorderthread.h"
#include "interfaces/irtppacketh264unitfu.h"
#include "interfaces/irtppacketh265unitfu.h"
#include "interfaces/iqrtspstream.h"
#include <QDebug>
#include <QStringList>

const QByteArray NAL_DELEMITER =QByteArrayLiteral("\x00\x00\x00\x01");

constexpr uint8_t H265_IDR_W_RADL =19;
constexpr uint8_t H265_IDR_N_LP =20;
constexpr uint8_t H265_CRA_NUT =21;

const ISDP::sAttribute *sdpFmtpAttribute(const ISDP::sMedia *media)
{
  if ( media==nullptr ) { return nullptr; }
  return media->attribytes.value(QStringLiteral("fmtp"), nullptr);
}

void appendBase64ParameterSet(QList<QByteArray> &parameterSets, const QString &rawParameterSet)
{
  const QByteArray parameterSet =QByteArray::fromBase64(rawParameterSet.toUtf8());
  if ( parameterSet.isEmpty() ) { return; }
  parameterSets.append(parameterSet);
}

QList<QByteArray> sdpCodecParameterSets(const ISDP::sMedia *media)
{
  QList<QByteArray> parameterSets;
  const ISDP::sAttribute *fmtp =sdpFmtpAttribute(media);
  if ( fmtp==nullptr ) { return parameterSets; }

  const QString rawH264ParameterSets =fmtp->parameters.value(QStringLiteral("sprop-parameter-sets"));
  if ( !rawH264ParameterSets.isEmpty() ) {
    const QStringList rawSPSPPS =rawH264ParameterSets.split(',');
    if ( rawSPSPPS.count()==2 ) {
      appendBase64ParameterSet(parameterSets, rawSPSPPS[0]);
      appendBase64ParameterSet(parameterSets, rawSPSPPS[1]);
    }
  }

  const QStringList h265ParameterNames ={
    QStringLiteral("sprop-vps"),
    QStringLiteral("sprop-sps"),
    QStringLiteral("sprop-pps")
  };
  for (const QString &parameterName : h265ParameterNames) {
    appendBase64ParameterSet(parameterSets, fmtp->parameters.value(parameterName));
  }

  return parameterSets;
}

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
  frame.append(packetData.constData()+payloadStart, packetData.size()-payloadStart);
}

RecorderThread::RecorderThread(): QObject(nullptr)
{

}

RecorderThread::~RecorderThread()
{

}

/**
* @brief Задают камеру, с которой работать
* @param streamer
*/
bool RecorderThread::setCamera(ICamera *camera)
{
  if ( camera==nullptr ) { return false; }
  _camera =camera;
  return true;
}

/**
* @brief Задают новый файл для записи
* @param recFileInfo
* @return
*/
bool RecorderThread::setRecFileInfo(TRecFileInfo *recFileInfo)
{
  if ( recFileInfo==nullptr ) { return false; }
  if ( _recFileInfo==recFileInfo ) { return true; }

  _busy =true;
  _recFileInfo =recFileInfo;

  //-- Откроем новый файл на запись. Если существовал, то перезапишем.
  if ( _outFile!=nullptr ) { _outFile->close(); }
  else { _outFile =new QFile(this); }

  _outFile->setFileName(_recFileInfo->path);
  if ( !_outFile->open(QIODevice::WriteOnly | ( _recFileInfo->size==0? QIODevice::Truncate : QIODevice::Append)) ) { _busy =false; return false; }
  _hasFirstIDRFrame =false;
  _frame.clear();

  //-- Первым делом в него нужно записать параметры кодека из SDP.
  for (const QByteArray &parameterSet : sdpCodecParameterSets(_camera->getSDPMedia())) {
    writeToOutFile(NAL_DELEMITER);
    writeToOutFile(parameterSet);
  }


  //--
  _busy =false;
  return true;
}

/**
* @brief Поток запущен
*/
void RecorderThread::onStarted()
{
  if ( _camera==nullptr ) { emit errored(); return; }
  if ( _recFileInfo==nullptr ) { emit errored(); return; }
  connect(dynamic_cast<NS_RSTP::IQRTSPStream*>(_camera->getStreamer()), &NS_RSTP::IQRTSPStream::newPacketAvaliable, this, &RecorderThread::onNewFrameAvaliable, Qt::DirectConnection);
}

/**
* @brief Есть новый кадр от потока камеры
*/
void RecorderThread::onNewFrameAvaliable(QSharedPointer<IRTPPacket> packet)
{
  //-- Запускаем обработку в нашем потоке, если не заняты, иначе вынуждены пропустить его, что бы не задерживать очередь новых кадров
  if ( _busy ) { return; }

  if ( packet.isNull() || _outFile==nullptr || !_outFile->isOpen() ) { return; }
  QMetaObject::invokeMethod(this, "processNewFrame", Qt::QueuedConnection, Q_ARG(QSharedPointer<IRTPPacket>, packet));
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
  if ( _frame.isEmpty() ) { return false; }

  if ( start ) {
    _frame.clear();
    _frameTimestamp =packet.timestamp();
  }
  else if ( packet.sequence()!=_nextSequence || packet.timestamp()!=_frameTimestamp ) {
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
  _busy =true;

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

  _busy =false;
}

/**
* @brief Пишем в файл QByteArray
* @param data
* @return
*/
bool RecorderThread::writeToOutFile(const QByteArray &data)
{
  if ( _outFile==nullptr ) { return false; }
  _outFile->write(data);
  _recFileInfo->size +=data.size();
  return true;
}

/**
* @brief Пишем в файл один байт
* @param data
* @return
*/
bool RecorderThread::writeToOutFile(uint8_t data)
{
  if ( _outFile==nullptr ) { return false; }
  _outFile->write((const char *)&data, 1);
  _recFileInfo->size +=1;
  return true;
}

/**
* @brief Пишем в файл массив байт
* @param data
* @param dataSize
* @return
*/
bool RecorderThread::writeToOutFile(uint8_t *data, size_t dataSize)
{
  if ( _outFile==nullptr || data==nullptr || dataSize==0 ) { return false; }
  _outFile->write((const char *)data, dataSize);
  _recFileInfo->size +=dataSize;
  return true;
}
