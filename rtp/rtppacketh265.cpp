#include "rtppacketh265.h"

RTPPacketH265::RTPPacketH265(RTPPacket &&rtpPacket): RTPPacket(std::move(rtpPacket))
{
}

RTPPacketH265::RTPPacketH265(const QByteArray &data): RTPPacket(data)
{
}

RTPPacketH265::RTPPacketH265(QByteArray &&data): RTPPacket(std::move(data))
{
}

bool RTPPacketH265::isValid() const
{
  if ( !RTPPacket::isValid() ) { return false; }
  return _data.size()-RTPPacket::payloadStart()-paddingSize()>=2;
}

/**
* @brief Отдаём заголовок пакета
* @return
*/
uint16_t RTPPacketH265::nalHeader() const
{
  return (static_cast<uint8_t>(_data[RTPPacket::payloadStart()])<<8) | static_cast<uint8_t>(_data[RTPPacket::payloadStart()+1]);
}

bool RTPPacketH265::setNALHeader(uint16_t nalHeader)
{
  _data[RTPPacket::payloadStart()] =(nalHeader&0xff00)>>8;
  _data[RTPPacket::payloadStart()+1] =(nalHeader&0x00ff);
  return true;
}

/**
* @brief Отдаём тип NAL юнита
* @return
*/
RTPPacketH265::NAL_TYPES RTPPacketH265::nalType() const
{
  return (NAL_TYPES)((static_cast<uint8_t>(_data[RTPPacket::payloadStart()])>>1)&0x3F);
}

bool RTPPacketH265::setNALType(NAL_TYPES nalType)
{
  uint16_t nalh =nalHeader()&0x81FF;
  return setNALHeader(nalh | ((nalType&0x3F)<<9));
}

/**
* @brief Отвечаем FU ли это юнит (один NAL пакет фрагментированный на несколько)
* @return
*/
bool RTPPacketH265::isFUUnit() const
{
  return RTPPacket::isFUUnit();
}

/**
* @brief RTP_Packet_H264::payloadStart
* @return
*/
qsizetype RTPPacketH265::payloadStart() const
{
  return RTPPacket::payloadStart()+2; //-- У нас 2 байта наш nalHeader()
}
